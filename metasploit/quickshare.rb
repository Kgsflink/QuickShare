##
# QuickShare Metasploit Auxiliary Module
# Category: File Transfer / Exfiltration
# Platform: Linux, Windows
#
# This module provides QuickShare functionality within the Metasploit Framework.
# It can:
#   1. Serve files to any target that has the session ID + optional password
#   2. Receive files from a running QuickShare server
#   3. Auto-generate QR codes and ngrok/tor tunnels
#
# Usage:
#   msf > use auxiliary/file_transfer/quickshare
#   msf auxiliary(quickshare) > set FILES /path/to/file.txt
#   msf auxiliary(quickshare) > set TUNNEL ngrok
#   msf auxiliary(quickshare) > run
##

require 'msf/core'
require 'socket'
require 'digest'
require 'securerandom'
require 'base64'
require 'open3'
require 'fileutils'
require 'timeout'
require 'thread'

class MetasploitModule < Msf::Auxiliary

  include Msf::Auxiliary::Report

  MAGIC           = "QUICKSHARE2"
  QS_VERSION      = "2.0.0"
  CHUNK_SIZE      = 65536
  DEFAULT_PORT    = 8765

  # Packet types (mirror C++ enum)
  PKT_HELLO       = 0x01
  PKT_AUTH_REQ    = 0x02
  PKT_AUTH_RESP   = 0x03
  PKT_FILE_INFO   = 0x04
  PKT_FILE_DATA   = 0x05
  PKT_FILE_ACK    = 0x06
  PKT_FILE_DONE   = 0x07
  PKT_FILE_LIST   = 0x08
  PKT_RESUME_REQ  = 0x09
  PKT_HASH_VERIFY = 0x0A
  PKT_ERROR_MSG   = 0x0B
  PKT_PING        = 0x0C
  PKT_PONG        = 0x0D
  PKT_CLOSE       = 0x0E

  def initialize(info = {})
    super(update_info(info,
      'Name'        => 'QuickShare Secure File Transfer',
      'Description' => %q{
        QuickShare is a cross-platform P2P file transfer tool with:
        - Unique session IDs for each transfer
        - SHA-256 file integrity verification
        - Optional password protection (PBKDF2)
        - Ngrok tunnel integration for internet access
        - Tor hidden service support
        - QR code generation for easy sharing
        - Chunked transfer with resume support
        - Multi-file transfer
      },
      'Author'      => ['QuickShare Contributors'],
      'License'     => MSF_LICENSE,
      'Platform'    => %w[linux win],
      'Actions'     => [
        ['Send',    { 'Description' => 'Share files with a session ID' }],
        ['Receive', { 'Description' => 'Download files from a QuickShare server' }],
      ],
      'DefaultAction' => 'Send',
      'References'  => [],
      'Notes'       => {
        'Stability'  => [CRASH_SAFE],
        'Reliability'=> [REPEATABLE_SESSION],
        'SideEffects'=> [NETWORK_TRAFFIC, ARTIFACTS_ON_DISK]
      }
    ))

    # ── Send options ──────────────────────────────
    register_options([
      OptPath.new('FILES', [false, 'File(s) to share (comma-separated)']),
      OptInt.new('LPORT',  [false, 'Listening port', DEFAULT_PORT]),
      OptString.new('PASSWORD', [false, 'Password protect the share']),
      OptEnum.new('TUNNEL', [false, 'Tunnel type', 'none', ['none','ngrok','tor']]),
      OptString.new('NGROK_TOKEN', [false, 'Ngrok authentication token']),
      OptInt.new('MAX_DOWNLOADS', [false, 'Max downloads (0=unlimited)', 0]),
      OptInt.new('EXPIRE', [false, 'Auto-expire seconds (0=never)', 0]),
      # ── Receive options ────────────────────────
      OptString.new('SESSION_ID', [false, 'Session ID to receive']),
      OptString.new('RHOST', [false, 'Remote host for receive']),
      OptInt.new('RPORT', [false, 'Remote port for receive', DEFAULT_PORT]),
      OptPath.new('SAVE_DIR', [false, 'Directory to save received files', '/tmp/qs_recv']),
      OptBool.new('VIA_TOR', [false, 'Connect via Tor', false]),
    ])
  end

  # ──────────────────────────────────────────────
  # Entry points
  # ──────────────────────────────────────────────
  def run
    case action.name
    when 'Send'    then run_send
    when 'Receive' then run_receive
    end
  end

  # ──────────────────────────────────────────────
  # SEND
  # ──────────────────────────────────────────────
  def run_send
    files_str = datastore['FILES'].to_s.strip
    if files_str.empty?
      fail_with(Failure::BadConfig, 'Set FILES option')
    end

    file_paths = files_str.split(',').map(&:strip).select { |f| File.exist?(f) }
    if file_paths.empty?
      fail_with(Failure::BadConfig, 'No valid files found')
    end

    session_id  = generate_session_id
    password    = datastore['PASSWORD'].to_s
    lport       = datastore['LPORT'].to_i
    max_dl      = datastore['MAX_DOWNLOADS'].to_i
    expire_sec  = datastore['EXPIRE'].to_i
    tunnel_type = datastore['TUNNEL'].to_s.downcase

    print_status("QuickShare v#{QS_VERSION} — Send Mode")
    print_status("Session ID : #{session_id}")

    # Hash and build file info
    files = file_paths.map do |path|
      size   = File.size(path)
      sha256 = hash_file(path)
      print_status("  #{File.basename(path)} (#{human_size(size)}) SHA256:#{sha256[0..15]}...")
      { name: File.basename(path), path: path, size: size, sha256: sha256 }
    end

    # Start server
    begin
      @server = TCPServer.new('0.0.0.0', lport)
    rescue Errno::EADDRINUSE
      fail_with(Failure::BadConfig, "Port #{lport} already in use")
    end

    local_ip   = Rex::Socket.source_address('8.8.8.8')
    share_url  = "qs://#{local_ip}:#{lport}/#{session_id}"
    @running   = true
    @dl_count  = 0

    # Tunnel
    if tunnel_type == 'ngrok'
      share_url = start_ngrok(lport) || share_url
    elsif tunnel_type == 'tor'
      onion = start_tor(lport)
      share_url = "http://#{onion}" if onion
    end

    print_share_banner(session_id, local_ip, lport, share_url, files, !password.empty?)
    print_qr(share_url)

    # Accept loop in thread
    start_time = Time.now
    accept_thread = Thread.new do
      while @running
        begin
          client = @server.accept_nonblock
          Thread.new(client) { |c| handle_client(c, files, session_id, password, max_dl) }
        rescue IO::WaitReadable
          sleep(0.1)
          # Check expiry
          if expire_sec > 0 && (Time.now - start_time) >= expire_sec
            print_status("Share expired after #{expire_sec}s")
            @running = false
          end
          if max_dl > 0 && @dl_count >= max_dl
            print_status("Max downloads (#{max_dl}) reached. Stopping.")
            @running = false
          end
        rescue => e
          break unless @running
          print_error("Accept error: #{e}")
        end
      end
    end

    print_status("Press Enter to stop server...")
    $stdin.gets rescue sleep(expire_sec > 0 ? expire_sec : 3600)
    @running = false
    @server.close rescue nil
    stop_tunnels
    accept_thread.kill
    print_good("Server stopped. Total downloads: #{@dl_count}")
  end

  # ──────────────────────────────────────────────
  # RECEIVE
  # ──────────────────────────────────────────────
  def run_receive
    host       = datastore['RHOST'].to_s
    port       = datastore['RPORT'].to_i
    session_id = datastore['SESSION_ID'].to_s
    password   = datastore['PASSWORD'].to_s
    save_dir   = datastore['SAVE_DIR'].to_s
    via_tor    = datastore['VIA_TOR']

    if host.empty?
      fail_with(Failure::BadConfig, 'Set RHOST')
    end

    FileUtils.mkdir_p(save_dir)
    print_status("Connecting to #{host}:#{port}")

    sock = if via_tor
      connect_via_tor(host, port)
    else
      connect_tcp(host, port)
    end

    unless sock
      fail_with(Failure::Unreachable, 'Connection failed')
    end
    print_good("Connected")

    # HELLO
    ptype, payload, _seq = recv_packet(sock)
    unless ptype == PKT_HELLO
      fail_with(Failure::UnexpectedReply, 'Bad handshake')
    end
    hello = payload.pack('C*')
    print_status("Server: #{hello}")

    # Verify session ID
    unless session_id.empty?
      sid_remote = hello.split('|').last.to_s.strip
      unless sid_remote == session_id
        fail_with(Failure::UnexpectedReply, "Session ID mismatch (got #{sid_remote})")
      end
    end

    # AUTH
    ptype, challenge, _seq = recv_packet(sock)
    if ptype == PKT_AUTH_REQ
      response = pbkdf2_sha256(password, challenge.pack('C*'), 1000, 32)
      send_packet(sock, PKT_AUTH_RESP, response.bytes)
      ptype, result, _ = recv_packet(sock)
      if result[0] != 0
        fail_with(Failure::NoAccess, 'Authentication failed')
      end
      print_good("Authenticated")
    end

    # File list
    ptype, payload, _ = recv_packet(sock)
    if ptype == PKT_FILE_LIST
      print_status("Remote files:")
      payload.pack('C*').split("\n").each do |line|
        next if line.empty?
        parts = line.split('|')
        print_status("  #{parts[0]} (#{human_size(parts[1].to_i)}) #{parts[2]}")
      end
    end

    # Receive loop
    total_received = 0
    loop do
      ptype, payload, _ = recv_packet(sock)
      break if ptype == PKT_FILE_DONE || ptype.nil?

      if ptype == PKT_FILE_INFO
        info_str = payload.pack('C*')
        parts    = info_str.split('|')
        fname    = parts[0]
        fsize    = parts[1].to_i
        fhash    = parts[2]
        fpath    = File.join(save_dir, fname)

        # Resume support
        offset = 0
        if File.exist?(fpath)
          offset = File.size(fpath)
          print_status("Resuming #{fname} from #{offset}")
          be64 = [offset].pack('Q>')
          send_packet(sock, PKT_RESUME_REQ, be64.bytes)
        else
          send_packet(sock, PKT_FILE_ACK, [])
        end

        print_status("Receiving: #{fname} (#{human_size(fsize)})")
        received = offset
        start_t  = Time.now

        File.open(fpath, offset > 0 ? 'ab' : 'wb') do |f|
          loop do
            ptype2, chunk, _ = recv_packet(sock)
            break if ptype2.nil?

            if ptype2 == PKT_HASH_VERIFY
              expected_hash = chunk.pack('C*').strip
              actual_hash   = hash_file(fpath)
              if actual_hash == expected_hash
                print_good("  ✓ Hash verified: #{fname}")
              else
                print_warning("  ✗ Hash mismatch! File may be corrupt: #{fname}")
              end
              break
            end

            break unless ptype2 == PKT_FILE_DATA
            f.write(chunk.pack('C*'))
            received += chunk.size
            total_received += chunk.size

            elapsed = [Time.now - start_t, 0.001].max
            speed   = (received - offset) / elapsed
            pct     = fsize > 0 ? (received.to_f / fsize * 100).round(1) : 0
            print "\r  [#{progress_bar(pct)}] #{pct}%  #{human_size(speed.to_i)}/s"
          end
        end
        puts
        print_good("Saved: #{fpath}")
        # Store as loot
        store_loot('quickshare.file', 'application/octet-stream', host,
                   File.read(fpath, encoding: 'binary'), fname,
                   "Received via QuickShare")
      end
    end

    sock.close
    print_good("Transfer complete. Total: #{human_size(total_received)}")
  end

  private

  # ──────────────────────────────────────────────
  # Protocol helpers
  # ──────────────────────────────────────────────
  def build_header(ptype, length, seq, checksum)
    # MAGIC(11) + type(1) + length(4 BE) + seq(4 BE) + flags(1) + checksum(1)
    hdr  = MAGIC.bytes
    hdr += [ptype]
    hdr += [length].pack('N').bytes
    hdr += [seq].pack('N').bytes
    hdr += [0x00, checksum]
    hdr
  end

  def send_packet(sock, ptype, payload_bytes, seq = 0)
    ck = payload_bytes.reduce(0) { |a, b| a ^ b }
    hdr = build_header(ptype, payload_bytes.size, seq, ck)
    sock.write((hdr + payload_bytes).pack('C*'))
  rescue => e
    print_error("Send error: #{e}")
  end

  def recv_packet(sock)
    hdr_raw = safe_read(sock, 22)  # HDR_SIZE
    return [nil, nil, nil] unless hdr_raw

    magic   = hdr_raw[0..10].pack('C*')
    return [nil, nil, nil] unless magic == MAGIC

    ptype   = hdr_raw[11]
    length  = hdr_raw[12..15].pack('C*').unpack1('N')
    seq     = hdr_raw[16..19].pack('C*').unpack1('N')
    # flags  = hdr_raw[20]
    # cksum  = hdr_raw[21]

    payload = length > 0 ? safe_read(sock, length) : []
    [ptype, payload, seq]
  rescue => e
    print_error("Recv error: #{e}")
    [nil, nil, nil]
  end

  def safe_read(sock, n)
    buf = []
    while buf.size < n
      chunk = sock.read(n - buf.size)
      return nil unless chunk && !chunk.empty?
      buf += chunk.bytes
    end
    buf
  end

  # ──────────────────────────────────────────────
  # Server: handle one client
  # ──────────────────────────────────────────────
  def handle_client(client, files, session_id, password, max_dl)
    peer = client.remote_address.ip_address rescue '?'
    seq  = 0

    if max_dl > 0 && @dl_count >= max_dl
      send_packet(client, PKT_ERROR_MSG, [0x01])
      client.close; return
    end

    # Send HELLO
    hello = "QUICKSHARE/#{QS_VERSION}|#{session_id}"
    send_packet(client, PKT_HELLO, hello.bytes, seq += 1)

    # Auth if password set
    unless password.empty?
      challenge = SecureRandom.random_bytes(16).bytes
      send_packet(client, PKT_AUTH_REQ, challenge, seq += 1)
      ptype, resp, _ = recv_packet(client)
      return unless ptype == PKT_AUTH_RESP
      expected = pbkdf2_sha256(password, challenge.pack('C*'), 1000, 32)
      ok = expected.bytes == resp
      send_packet(client, PKT_AUTH_RESP, [ok ? 0x00 : 0x01], seq += 1)
      unless ok
        print_warning("Auth failed from #{peer}")
        client.close; return
      end
      print_good("Auth OK from #{peer}")
    end

    # Send file list
    list_str = files.map { |f| "#{f[:name]}|#{f[:size]}|#{f[:sha256]}" }.join("\n") + "\n"
    send_packet(client, PKT_FILE_LIST, list_str.bytes, seq += 1)

    # Transfer each file
    files.each do |fi|
      send_file_to(client, fi, peer, seq)
      seq += 100
    end

    send_packet(client, PKT_FILE_DONE, [], seq += 1)
    @dl_count += 1
    print_good("Transfer complete to #{peer}")
    client.close
  rescue => e
    print_error("Client error: #{e}")
    client.close rescue nil
  end

  def send_file_to(client, fi, peer, seq)
    info_str = "#{fi[:name]}|#{fi[:size]}|#{fi[:sha256]}"
    send_packet(client, PKT_FILE_INFO, info_str.bytes, seq += 1)

    # Check for resume request
    offset = 0
    ptype, payload, _ = recv_packet(client)
    if ptype == PKT_RESUME_REQ && payload.size == 8
      offset = payload.pack('C*').unpack1('Q>')
      print_status("  Resume from #{offset} for #{fi[:name]}")
    end

    File.open(fi[:path], 'rb') do |f|
      f.seek(offset) if offset > 0
      sent     = offset
      start_t  = Time.now
      loop do
        chunk = f.read(CHUNK_SIZE)
        break unless chunk && !chunk.empty?
        send_packet(client, PKT_FILE_DATA, chunk.bytes, seq += 1)
        sent += chunk.size
        elapsed = [Time.now - start_t, 0.001].max
        speed   = (sent - offset).to_f / elapsed
        pct     = fi[:size] > 0 ? (sent.to_f / fi[:size] * 100).round(1) : 0
        print "\r  Sending #{fi[:name]}: [#{progress_bar(pct)}] #{pct}%  #{human_size(speed.to_i)}/s"
      end
    end
    puts
    # Send hash
    send_packet(client, PKT_HASH_VERIFY, fi[:sha256].bytes, seq += 1)
  end

  # ──────────────────────────────────────────────
  # Crypto helpers (pure Ruby — no gems required)
  # ──────────────────────────────────────────────
  def hash_file(path)
    sha = Digest::SHA256.new
    File.open(path, 'rb') { |f| sha << f.read(65536) until f.eof? }
    sha.hexdigest
  end

  def pbkdf2_sha256(password, salt, iterations, key_len)
    require 'openssl' rescue nil
    if defined?(OpenSSL::PKCS5)
      OpenSSL::PKCS5.pbkdf2_hmac(password, salt, iterations, key_len, 'SHA256')
    else
      # Fallback simple HMAC chain
      key = password
      result = ''
      (1..((key_len + 31) / 32)).each do |block_num|
        u = [salt, [block_num].pack('N')].join
        t = OpenSSL::HMAC.digest('SHA256', key, u) rescue u
        prev = t
        (iterations - 1).times do
          u = OpenSSL::HMAC.digest('SHA256', key, prev) rescue prev
          t = t.bytes.zip(u.bytes).map { |a,b| a ^ b }.pack('C*')
          prev = u
        end
        result += t
      end
      result[0, key_len]
    end
  end

  # ──────────────────────────────────────────────
  # Session ID
  # ──────────────────────────────────────────────
  def generate_session_id
    chars = 'ABCDEFGHJKLMNPQRSTUVWXYZ23456789'
    id    = (1..12).map { chars[SecureRandom.random_number(chars.size)] }.join
    "#{id[0..2]}-#{id[3..5]}-#{id[6..11]}"
  end

  # ──────────────────────────────────────────────
  # Ngrok integration
  # ──────────────────────────────────────────────
  def start_ngrok(port)
    token = datastore['NGROK_TOKEN'].to_s
    unless system('which ngrok > /dev/null 2>&1')
      print_warning('ngrok not found. Skipping tunnel.')
      return nil
    end
    system("ngrok config add-authtoken #{token} > /dev/null 2>&1") unless token.empty?
    Process.spawn("ngrok tcp #{port} --log=stdout > /tmp/qs_ngrok.log 2>&1")
    30.times do
      sleep(1)
      output = `curl -s http://127.0.0.1:4040/api/tunnels 2>/dev/null`
      if (m = output.match(/"public_url":"(tcp:\/\/[^"]+)"/))
        url = m[1]
        print_good("Ngrok tunnel: #{url}")
        @ngrok_pid = $?
        return url
      end
    end
    print_warning('Ngrok tunnel timeout')
    nil
  end

  def start_tor(port)
    unless system('which tor > /dev/null 2>&1')
      print_warning('tor not found. Skipping onion service.')
      return nil
    end
    hs_dir = '/tmp/qs_hidden_service'
    FileUtils.mkdir_p(hs_dir)
    File.chmod(0700, hs_dir)
    torrc = "/tmp/qs_torrc"
    File.write(torrc, <<~TORRC)
      SocksPort 0
      HiddenServiceDir #{hs_dir}
      HiddenServicePort 80 127.0.0.1:#{port}
      Log notice file /tmp/qs_tor.log
    TORRC
    @tor_pid = Process.spawn("tor -f #{torrc} > /dev/null 2>&1")
    60.times do
      sleep(2)
      hostname_file = "#{hs_dir}/hostname"
      if File.exist?(hostname_file)
        onion = File.read(hostname_file).strip
        print_good("Tor hidden service: http://#{onion}")
        return onion
      end
    end
    print_warning('Tor hidden service timeout')
    nil
  end

  def stop_tunnels
    system('pkill -f "ngrok tcp" 2>/dev/null')
    system("pkill -f 'tor -f /tmp/qs_torrc' 2>/dev/null")
  end

  # ──────────────────────────────────────────────
  # TCP / Tor connect
  # ──────────────────────────────────────────────
  def connect_tcp(host, port, timeout = 15)
    Timeout.timeout(timeout) { TCPSocket.new(host, port) }
  rescue => e
    print_error("Connect failed: #{e}")
    nil
  end

  def connect_via_tor(host, port, socks_port = 9050)
    print_status("Connecting via Tor SOCKS5...")
    sock = TCPSocket.new('127.0.0.1', socks_port)
    # SOCKS5 negotiate
    sock.write("\x05\x01\x00")
    resp = sock.read(2)
    return nil unless resp && resp.bytes[1] == 0x00
    # SOCKS5 connect to host
    req = "\x05\x01\x00\x03" + [host.size].pack('C') + host + [port].pack('n')
    sock.write(req)
    resp = sock.read(10)
    return nil unless resp && resp.bytes[1] == 0x00
    print_good("Tor SOCKS5 connected")
    sock
  rescue => e
    print_error("Tor connect failed: #{e}")
    nil
  end

  # ──────────────────────────────────────────────
  # QR Code (terminal art via qrencode if available)
  # ──────────────────────────────────────────────
  def print_qr(url)
    if system('which qrencode > /dev/null 2>&1')
      output = `qrencode -t ANSIUTF8 "#{url}" 2>/dev/null`
      puts output unless output.empty?
    else
      print_status("Install qrencode for QR codes: sudo apt install qrencode")
      print_status("URL: #{url}")
    end
  end

  # ──────────────────────────────────────────────
  # UI helpers
  # ──────────────────────────────────────────────
  def print_share_banner(session_id, ip, port, url, files, password_set)
    print_line
    print_line "╔══════════════════════════════════════════════════════╗"
    print_line "║        QUICKSHARE — Files Ready to Send              ║"
    print_line "╠══════════════════════════════════════════════════════╣"
    print_line "║  Session ID : #{session_id.ljust(38)}║"
    print_line "║  Local IP   : #{("#{ip}:#{port}").ljust(38)}║"
    print_line "║  Share URL  : #{url[0..37].ljust(38)}║"
    print_line "║  Password   : #{(password_set ? 'PROTECTED' : 'None').ljust(38)}║"
    print_line "╠══════════════════════════════════════════════════════╣"
    files.each do |f|
      info = "#{f[:name]} (#{human_size(f[:size])})"
      print_line "║  📄 #{info.ljust(47)}║"
      print_line "║     #{f[:sha256][0..47]}  ║"
    end
    print_line "╚══════════════════════════════════════════════════════╝"
    print_line
    print_line "Receive command:"
    print_line "  msf > use auxiliary/file_transfer/quickshare"
    print_line "  msf > set ACTION Receive"
    print_line "  msf > set RHOST #{ip}"
    print_line "  msf > set RPORT #{port}"
    print_line "  msf > set SESSION_ID #{session_id}"
    print_line "  msf > run"
    print_line
  end

  def progress_bar(pct, width = 30)
    filled = (pct / 100.0 * width).round
    ('█' * filled) + ('░' * (width - filled))
  end

  def human_size(bytes)
    return "#{bytes} B"   if bytes < 1024
    return "#{'%.1f' % (bytes/1024.0)} KB" if bytes < 1024**2
    return "#{'%.1f' % (bytes/1024.0**2)} MB" if bytes < 1024**3
    "#{'%.1f' % (bytes/1024.0**3)} GB"
  end

end
