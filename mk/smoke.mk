# Quick tests: start, type a few commands, look at the log. More tests: tests/README.md.

smoke: smoke32 smoke64

smoke32: all32
	@echo "=> Interactive boot smoke test: 32-bit"
	@rm -f $(BUILD_DIR)/smoke32.ppm $(BUILD_DIR)/serial32.log
	@($(WAIT_LOG) $(BUILD_DIR)/serial32.log 'entering terminal' 30; printf '$(SMOKE_COMMANDS)' | $(QEMU_SENDKEYS); $(WAIT_LOG) $(BUILD_DIR)/serial32.log '^hello\r?$$' 15; echo 'screendump $(BUILD_DIR)/smoke32.ppm'; echo quit) | $(QEMU32) -drive file=$(IMAGE_FILE),format=raw,if=ide -serial file:$(BUILD_DIR)/serial32.log -monitor stdio -display none -no-reboot -no-shutdown >/dev/null
	@test -s $(BUILD_DIR)/smoke32.ppm
	@grep -aq '^hello' $(BUILD_DIR)/serial32.log
	@echo "=> Wrote $(BUILD_DIR)/smoke32.ppm"

smoke64: all64
	@echo "=> Interactive boot smoke test: 64-bit"
	@rm -f $(BUILD_DIR)/smoke64.ppm $(BUILD_DIR)/serial64.log
	@($(WAIT_LOG) $(BUILD_DIR)/serial64.log 'entering terminal' 30; printf '$(SMOKE_COMMANDS)' | $(QEMU_SENDKEYS); $(WAIT_LOG) $(BUILD_DIR)/serial64.log '^hello\r?$$' 15; echo 'screendump $(BUILD_DIR)/smoke64.ppm'; echo quit) | $(QEMU64) -drive file=$(IMAGE_FILE_64),format=raw,if=ide -serial file:$(BUILD_DIR)/serial64.log -monitor stdio -display none -no-reboot -no-shutdown >/dev/null
	@test -s $(BUILD_DIR)/smoke64.ppm
	@grep -aq '^hello' $(BUILD_DIR)/serial64.log
	@echo "=> Wrote $(BUILD_DIR)/smoke64.ppm"

smoke32-net: all32
	@echo "=> Network boot smoke test: 32-bit RTL8139 + COM1"
	@rm -f $(BUILD_DIR)/tcp32-received.log $(BUILD_DIR)/serial32-net.log
	@python3 tests/smoke/tcp_smoke_server.py $(BUILD_DIR)/tcp32-received.log 8080 & server=$$!; \
	($(WAIT_LOG) $(BUILD_DIR)/serial32-net.log 'entering terminal' 30; printf 'net\n' | $(QEMU_SENDKEYS); sleep 1; printf 'sudo net up\n' | $(QEMU_SENDKEYS); $(WAIT_LOG) $(BUILD_DIR)/serial32-net.log 'DHCPACK received' 15; sleep 2; printf 'dns example.com | tee /dev/ttyS0\n' | $(QEMU_SENDKEYS); $(WAIT_LOG) $(BUILD_DIR)/serial32-net.log '^[0-9]+[.][0-9]+[.][0-9]+[.][0-9]+' 15; printf 'net neighbors\n' | $(QEMU_SENDKEYS); sleep 1; printf 'ping -c 2 10.0.2.2 | tee /dev/ttyS0\n' | $(QEMU_SENDKEYS); sleep 3; printf 'echo hello-tcp-from-mrhakos | nc 10.0.2.2 8080\n' | $(QEMU_SENDKEYS); sleep 4; printf 'net\n' | $(QEMU_SENDKEYS); sleep 3; echo 'screendump $(BUILD_DIR)/smoke32-net.ppm'; echo quit) | $(QEMU32) -drive file=$(IMAGE_FILE),format=raw,if=ide -netdev user,id=net0 -device rtl8139,netdev=net0 -serial file:$(BUILD_DIR)/serial32-net.log -monitor stdio -display none -no-reboot -no-shutdown >/dev/null; \
	wait $$server
	@test -s $(BUILD_DIR)/smoke32-net.ppm
	@test -s $(BUILD_DIR)/serial32-net.log
	@grep -aq 'DHCPACK received' $(BUILD_DIR)/serial32-net.log
	@grep -aqE '^[0-9]+[.][0-9]+[.][0-9]+[.][0-9]+' $(BUILD_DIR)/serial32-net.log
	@grep -aq 'bytes from 10.0.2.2: icmp_seq=' $(BUILD_DIR)/serial32-net.log
	@grep -aq 'hello-tcp-from-mrhakos' $(BUILD_DIR)/tcp32-received.log
	@echo "=> Wrote $(BUILD_DIR)/smoke32-net.ppm and $(BUILD_DIR)/serial32-net.log"

smoke32-net-e1000: all32
	@echo "=> Network boot smoke test: 32-bit Intel E1000 + COM1"
	@rm -f $(BUILD_DIR)/tcp32-e1000-received.log $(BUILD_DIR)/serial32-e1000-net.log
	@python3 tests/smoke/tcp_smoke_server.py $(BUILD_DIR)/tcp32-e1000-received.log 8080 & server=$$!; \
	($(WAIT_LOG) $(BUILD_DIR)/serial32-e1000-net.log 'entering terminal' 30; printf 'net\n' | $(QEMU_SENDKEYS); sleep 1; printf 'sudo net up\n' | $(QEMU_SENDKEYS); $(WAIT_LOG) $(BUILD_DIR)/serial32-e1000-net.log 'DHCPACK received' 15; sleep 2; printf 'dns example.com | tee /dev/ttyS0\n' | $(QEMU_SENDKEYS); $(WAIT_LOG) $(BUILD_DIR)/serial32-e1000-net.log '^[0-9]+[.][0-9]+[.][0-9]+[.][0-9]+' 15; printf 'ping -c 2 10.0.2.2 | tee /dev/ttyS0\n' | $(QEMU_SENDKEYS); sleep 3; printf 'echo hello-e1000-from-mrhakos | nc 10.0.2.2 8080\n' | $(QEMU_SENDKEYS); sleep 4; printf 'net\n' | $(QEMU_SENDKEYS); sleep 3; echo 'screendump $(BUILD_DIR)/smoke32-e1000-net.ppm'; echo quit) | $(QEMU32) -drive file=$(IMAGE_FILE),format=raw,if=ide -netdev user,id=net0 -device e1000,netdev=net0 -serial file:$(BUILD_DIR)/serial32-e1000-net.log -monitor stdio -display none -no-reboot -no-shutdown >/dev/null; \
	wait $$server
	@test -s $(BUILD_DIR)/smoke32-e1000-net.ppm
	@test -s $(BUILD_DIR)/serial32-e1000-net.log
	@grep -aq 'Intel E1000 detected' $(BUILD_DIR)/serial32-e1000-net.log
	@grep -aq 'DHCPACK received' $(BUILD_DIR)/serial32-e1000-net.log
	@grep -aqE '^[0-9]+[.][0-9]+[.][0-9]+[.][0-9]+' $(BUILD_DIR)/serial32-e1000-net.log
	@grep -aq 'bytes from 10.0.2.2: icmp_seq=' $(BUILD_DIR)/serial32-e1000-net.log
	@grep -aq 'hello-e1000-from-mrhakos' $(BUILD_DIR)/tcp32-e1000-received.log
	@echo "=> Wrote $(BUILD_DIR)/smoke32-e1000-net.ppm and $(BUILD_DIR)/serial32-e1000-net.log"

smoke32-tor: all32
	@echo "=> Native Tor smoke test: 32-bit RTL8139 + COM1"
	@rm -f $(BUILD_DIR)/smoke32-tor.ppm $(BUILD_DIR)/serial32-tor.log
	@($(WAIT_LOG) $(BUILD_DIR)/serial32-tor.log 'entering terminal' 30; printf 'tor stream\n' | $(QEMU_SENDKEYS); $(WAIT_LOG) $(BUILD_DIR)/serial32-tor.log 'RELAY stream data received' 110; echo 'screendump $(BUILD_DIR)/smoke32-tor.ppm'; echo quit) | $(QEMU32) -drive file=$(IMAGE_FILE),format=raw,if=ide -netdev user,id=net0 -device rtl8139,netdev=net0 -serial file:$(BUILD_DIR)/serial32-tor.log -monitor stdio -display none -no-reboot -no-shutdown >/dev/null
	@test -s $(BUILD_DIR)/smoke32-tor.ppm
	@test -s $(BUILD_DIR)/serial32-tor.log
	@grep -aq 'DHCPACK received' $(BUILD_DIR)/serial32-tor.log
	@grep -aq 'TLSv1.3 handshake established' $(BUILD_DIR)/serial32-tor.log
	@grep -aq 'ntor circuit established (guard)' $(BUILD_DIR)/serial32-tor.log
	@grep -aq 'RELAY stream data received' $(BUILD_DIR)/serial32-tor.log
	@echo "=> Wrote $(BUILD_DIR)/smoke32-tor.ppm and $(BUILD_DIR)/serial32-tor.log"

smoke32-tor-anon: all32
	@echo "=> Native Tor 3-hop smoke test: 32-bit RTL8139 + COM1"
	@rm -f $(BUILD_DIR)/smoke32-tor-anon.ppm $(BUILD_DIR)/serial32-tor-anon.log
	@($(WAIT_LOG) $(BUILD_DIR)/serial32-tor-anon.log 'entering terminal' 30; printf 'tor anon example.com /\n' | $(QEMU_SENDKEYS); $(WAIT_LOG) $(BUILD_DIR)/serial32-tor-anon.log 'exit stream data received' 195; echo 'screendump $(BUILD_DIR)/smoke32-tor-anon.ppm'; echo quit) | $(QEMU32) -drive file=$(IMAGE_FILE),format=raw,if=ide -netdev user,id=net0 -device rtl8139,netdev=net0 -serial file:$(BUILD_DIR)/serial32-tor-anon.log -monitor stdio -display none -no-reboot -no-shutdown >/dev/null
	@test -s $(BUILD_DIR)/smoke32-tor-anon.ppm
	@test -s $(BUILD_DIR)/serial32-tor-anon.log
	@grep -aq 'DHCPACK received' $(BUILD_DIR)/serial32-tor-anon.log
	@grep -aq 'TLSv1.3 handshake established' $(BUILD_DIR)/serial32-tor-anon.log
	@grep -aq 'ntor circuit established (guard)' $(BUILD_DIR)/serial32-tor-anon.log
	@grep -aq 'EXTEND2 middle hop established' $(BUILD_DIR)/serial32-tor-anon.log
	@grep -aq 'EXTEND2 exit hop established' $(BUILD_DIR)/serial32-tor-anon.log
	@grep -aq '3-hop circuit established' $(BUILD_DIR)/serial32-tor-anon.log
	@grep -aq 'exit stream data received' $(BUILD_DIR)/serial32-tor-anon.log
	@echo "=> Wrote $(BUILD_DIR)/smoke32-tor-anon.ppm and $(BUILD_DIR)/serial32-tor-anon.log"

smoke32-tor-ip: all32
	@echo "=> Native Tor 3-hop public-IP smoke test: 32-bit RTL8139 + COM1"
	@rm -f $(BUILD_DIR)/smoke32-tor-ip.ppm $(BUILD_DIR)/serial32-tor-ip.log
	@($(WAIT_LOG) $(BUILD_DIR)/serial32-tor-ip.log 'entering terminal' 30; printf 'tor ip\n' | $(QEMU_SENDKEYS); $(WAIT_LOG) $(BUILD_DIR)/serial32-tor-ip.log 'public IP over Tor exit:' 210; echo 'screendump $(BUILD_DIR)/smoke32-tor-ip.ppm'; echo quit) | $(QEMU32) -drive file=$(IMAGE_FILE),format=raw,if=ide -netdev user,id=net0 -device rtl8139,netdev=net0 -serial file:$(BUILD_DIR)/serial32-tor-ip.log -monitor stdio -display none -no-reboot -no-shutdown >/dev/null
	@test -s $(BUILD_DIR)/smoke32-tor-ip.ppm
	@test -s $(BUILD_DIR)/serial32-tor-ip.log
	@grep -aq 'DHCPACK received' $(BUILD_DIR)/serial32-tor-ip.log
	@grep -aq 'TLSv1.3 handshake established' $(BUILD_DIR)/serial32-tor-ip.log
	@grep -aq '3-hop circuit established' $(BUILD_DIR)/serial32-tor-ip.log
	@grep -aq 'public IP over Tor exit:' $(BUILD_DIR)/serial32-tor-ip.log
	@echo "=> Wrote $(BUILD_DIR)/smoke32-tor-ip.ppm and $(BUILD_DIR)/serial32-tor-ip.log"

smoke32-https: all32
	@echo "=> HTTPS smoke test: 32-bit RTL8139 + TLS 1.3 curl"
	@rm -f $(BUILD_DIR)/smoke32-https.ppm $(BUILD_DIR)/serial32-https.log
	@($(WAIT_LOG) $(BUILD_DIR)/serial32-https.log 'entering terminal' 30; printf 'curl https://example.com/ | tee /dev/ttyS0\n' | $(QEMU_SENDKEYS); $(WAIT_LOG) $(BUILD_DIR)/serial32-https.log '</html>' 45; echo 'screendump $(BUILD_DIR)/smoke32-https.ppm'; echo quit) | $(QEMU32) -drive file=$(IMAGE_FILE),format=raw,if=ide -netdev user,id=net0 -device rtl8139,netdev=net0 -serial file:$(BUILD_DIR)/serial32-https.log -monitor stdio -display none -no-reboot -no-shutdown >/dev/null
	@test -s $(BUILD_DIR)/smoke32-https.ppm
	@test -s $(BUILD_DIR)/serial32-https.log
	@grep -aq 'DHCPACK received' $(BUILD_DIR)/serial32-https.log
	@grep -aq 'certificate verified' $(BUILD_DIR)/serial32-https.log
	@grep -aq 'TLSv1.3 handshake established' $(BUILD_DIR)/serial32-https.log
	@echo "=> Wrote $(BUILD_DIR)/smoke32-https.ppm and $(BUILD_DIR)/serial32-https.log"

smoke32-curl-socks5: all32
	@echo "=> curl over SOCKS5 smoke test: 32-bit RTL8139 + external SOCKS5 proxy"
	@rm -f $(BUILD_DIR)/smoke32-curl-socks5.ppm $(BUILD_DIR)/serial32-curl-socks5.log $(BUILD_DIR)/curl-socks5-received.log
	@python3 tests/smoke/socks5_smoke_server.py $(BUILD_DIR)/curl-socks5-received.log 1080 & server=$$!; \
	($(WAIT_LOG) $(BUILD_DIR)/serial32-curl-socks5.log 'entering terminal' 30; printf 'curl -x socks5://10.0.2.2:1080 http://example.com/ | tee /dev/ttyS0\n' | $(QEMU_SENDKEYS); $(WAIT_LOG) $(BUILD_DIR)/serial32-curl-socks5.log 'hello-through-socks5' 25; echo 'screendump $(BUILD_DIR)/smoke32-curl-socks5.ppm'; echo quit) | $(QEMU32) -drive file=$(IMAGE_FILE),format=raw,if=ide -netdev user,id=net0 -device rtl8139,netdev=net0 -serial file:$(BUILD_DIR)/serial32-curl-socks5.log -monitor stdio -display none -no-reboot -no-shutdown >/dev/null; \
	wait $$server
	@test -s $(BUILD_DIR)/smoke32-curl-socks5.ppm
	@test -s $(BUILD_DIR)/serial32-curl-socks5.log
	@grep -aq 'DHCPACK received' $(BUILD_DIR)/serial32-curl-socks5.log
	@grep -aq 'hello-through-socks5' $(BUILD_DIR)/serial32-curl-socks5.log
	@grep -aq 'GET / HTTP/1.1' $(BUILD_DIR)/curl-socks5-received.log
	@grep -aq 'dest=example.com:80' $(BUILD_DIR)/curl-socks5-received.log
	@echo "=> Wrote $(BUILD_DIR)/smoke32-curl-socks5.ppm and $(BUILD_DIR)/serial32-curl-socks5.log"

smoke32-tor-curl: all32
	@echo "=> Persistent Tor + curl smoke test: 32-bit RTL8139 + COM1"
	@rm -f $(BUILD_DIR)/smoke32-tor-curl.ppm $(BUILD_DIR)/serial32-tor-curl.log
	@($(WAIT_LOG) $(BUILD_DIR)/serial32-tor-curl.log 'entering terminal' 30; printf 'tor on\n' | $(QEMU_SENDKEYS); $(WAIT_LOG) $(BUILD_DIR)/serial32-tor-curl.log 'persistent Tor mode ON' 245; printf 'curl http://api.ipify.org/ | tee /dev/ttyS0\n' | $(QEMU_SENDKEYS); $(WAIT_LOG) $(BUILD_DIR)/serial32-tor-curl.log '^[0-9]+[.][0-9]+[.][0-9]+[.][0-9]+' 60; echo 'screendump $(BUILD_DIR)/smoke32-tor-curl.ppm'; echo quit) | $(QEMU32) -drive file=$(IMAGE_FILE),format=raw,if=ide -netdev user,id=net0 -device rtl8139,netdev=net0 -serial file:$(BUILD_DIR)/serial32-tor-curl.log -monitor stdio -display none -no-reboot -no-shutdown >/dev/null
	@test -s $(BUILD_DIR)/smoke32-tor-curl.ppm
	@test -s $(BUILD_DIR)/serial32-tor-curl.log
	@grep -aq 'DHCPACK received' $(BUILD_DIR)/serial32-tor-curl.log
	@grep -aq 'persistent Tor mode ON' $(BUILD_DIR)/serial32-tor-curl.log
	@grep -aq '3-hop circuit established' $(BUILD_DIR)/serial32-tor-curl.log
	@grep -aqE '^[0-9]+[.][0-9]+[.][0-9]+[.][0-9]+' $(BUILD_DIR)/serial32-tor-curl.log
	@echo "=> Persistent Tor + curl smoke PASSED"
	@echo "=> Wrote $(BUILD_DIR)/smoke32-tor-curl.ppm and $(BUILD_DIR)/serial32-tor-curl.log"

smoke64-net: all64
	@echo "=> Network boot smoke test: 64-bit RTL8139 + COM1"
	@rm -f $(BUILD_DIR)/tcp64-received.log $(BUILD_DIR)/serial64-net.log
	@python3 tests/smoke/tcp_smoke_server.py $(BUILD_DIR)/tcp64-received.log 8080 & server=$$!; \
	($(WAIT_LOG) $(BUILD_DIR)/serial64-net.log 'entering terminal' 30; printf 'net\n' | $(QEMU_SENDKEYS); sleep 1; printf 'sudo net up\n' | $(QEMU_SENDKEYS); $(WAIT_LOG) $(BUILD_DIR)/serial64-net.log 'DHCPACK received' 15; sleep 2; printf 'dns example.com | tee /dev/ttyS0\n' | $(QEMU_SENDKEYS); $(WAIT_LOG) $(BUILD_DIR)/serial64-net.log '^[0-9]+[.][0-9]+[.][0-9]+[.][0-9]+' 15; printf 'net neighbors\n' | $(QEMU_SENDKEYS); sleep 1; printf 'ping -c 2 10.0.2.2 | tee /dev/ttyS0\n' | $(QEMU_SENDKEYS); sleep 3; printf 'echo hello-tcp-from-mrhakos64 | nc 10.0.2.2 8080\n' | $(QEMU_SENDKEYS); sleep 4; printf 'net\n' | $(QEMU_SENDKEYS); sleep 3; echo 'screendump $(BUILD_DIR)/smoke64-net.ppm'; echo quit) | $(QEMU64) -drive file=$(IMAGE_FILE_64),format=raw,if=ide -netdev user,id=net0 -device rtl8139,netdev=net0 -serial file:$(BUILD_DIR)/serial64-net.log -monitor stdio -display none -no-reboot -no-shutdown >/dev/null; \
	wait $$server
	@test -s $(BUILD_DIR)/smoke64-net.ppm
	@test -s $(BUILD_DIR)/serial64-net.log
	@grep -aq 'DHCPACK received' $(BUILD_DIR)/serial64-net.log
	@grep -aqE '^[0-9]+[.][0-9]+[.][0-9]+[.][0-9]+' $(BUILD_DIR)/serial64-net.log
	@grep -aq 'bytes from 10.0.2.2: icmp_seq=' $(BUILD_DIR)/serial64-net.log
	@grep -aq 'hello-tcp-from-mrhakos64' $(BUILD_DIR)/tcp64-received.log
	@echo "=> Wrote $(BUILD_DIR)/smoke64-net.ppm and $(BUILD_DIR)/serial64-net.log"

# The tests in tests/ (see tests/README.md): commands on both systems, and what runs on this computer.
test: all64 all32
	@python3 tests/run.py
	@sh tests/bluetooth/keys.sh
	@sh tests/touchpad/gestures.sh
	@sh tests/kernel/heap.sh
	@sh tests/scans/scans.sh
	@sh tests/browser/cookies.sh
check-docs:
	@python3 tests/check_docs.py
