#ifndef NETTOOLS_HPP
#define NETTOOLS_HPP

// Background network upkeep: receive, retransmit, DHCP. When an address
// arrives /etc/resolv.conf is rewritten. Call often.
void netTick();
// Make sure there is an address, running DHCP if needed. Reports on stderr.
bool netReady(const char* command);
// In Tor mode: refuse a command that would use the real address.
bool torBlocks(const char* command);
// Idle-time work: clock and authority list. Gives up as soon as a key is pressed.
void netIdle();
// Parts of the `date` and `sys` commands.
int dateSync(int argc, char** argv);
int dateSource(int argc, char** argv);
int sysCertificates(int argc, char** argv);

#endif
