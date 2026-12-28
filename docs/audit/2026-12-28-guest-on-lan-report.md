# A virtual machine on a card's network, 2026-12-28

Branch `bridge-device`, from main `c6c6c602`. Backlog NET-17, its "a device as a port of a bridge". Wanted by CeeVM: a
guest behind an engine's own NAT cannot be reached, and its connections end with that engine, so it cannot move to
another host.

## The decision

- **The card keeps the machine's address.** On Linux a card that becomes a port loses its use as an interface: address,
  lease and routes have to move to the bridge, and a machine that is reached by that card is cut off when a step fails.
  Here the machine is on the bridge by the card. Joining and leaving change nothing for its own connections, so a virtual
  machine may start and stop on a machine that is only reached over the network.
- **`promisc` in `netif_ops`** is what makes a card able to: a driver without it is refused, rather than a bridge that
  hears nothing for its guests. `igb` and `netvsc` have it; NET-17 names the others.
- **One device, `/dev/net/port`, and no tool.** An engine says the card's name and its guest's hardware address. The
  kernel makes the bridge with the first guest and takes it away with the last, however the last one leaves.
- **A guest speaks from its own address alone**, and one that is the card's, the bridge's or another guest's there is
  refused. What a guest sends never enters the machine's own network stack as if it had come by an interface of the
  machine's: a tap of this kind whose bridge is gone drops its frames (`NETIF_GUEST`).
- The firewall does not see these frames, as it does not see those between two machines on the network's switch. What a
  guest says in ARP is not checked either: it is as trusted there as any machine beside this one.

## Mended on the way

A boot with `igb` alone failed at `net-harness`, on main as here: `ether_output` padded a short frame to 60 bytes while
its checksum was still left to the card, and QEMU's 82576 counts that padding in the segment's length. Every TCP frame of
less than 60 bytes left with a sum too small by its padding, and no connection from outside was completed. The checksum
of such a frame is now finished before the padding, for every card. A first mend, in `igb`, did nothing: the driver never
sees a short frame.

`net-firewall` failed on Hyper-V in one run with a network: the gateway answers what the test sends it with an ICMP
"unreachable", which the test took for its guest's. It passes such a datagram over now, and says so.

`tools/hyperv-vmx-run.sh` could start from a disk whose copy was not exact. It compares the copy now, and writes the
image's holes too: with them left out, the copy differed after a run had used the disk before. Why is not known.

`netvsc` used an RNDIS request's kind for its id. An answer that came after its request had been given up would have been
taken for the next one of that kind. Each request now has an id of its own.

## Tests

- `test_netdev`: a card in a bridge (who hears what, the machine's own frames, a bridge that is down, MTU, refusals); a
  card's guests (the bridge that comes and goes, names that are taken, each failure leaving nothing).
- `test_netport` (new): the line, the frames, the refusals. `test_igb`: the receive control register over restarts.
  `test_vmbus`: the packet filter, a refusal, and an answer that is late.
- `test_ether`: a padded frame's checksum, summed again by the test itself; it fails without the change. The digest of the
  old code was taken again with no checksum asked for in short frames, and the new code gives the same.
- `porttest` (new, CeeSafe; run at boot by `rc.test`): the program is the guest. DHCP, ARP and `ping` with the real
  network behind the card and with the machine itself; a second guest beside it; the bridge gone after both.

## Validation

On the commits of the pull request, on one PC (Linux in WSL, and Hyper-V):

| Check | Result |
|---|---|
| Host tests, all 143 | pass |
| QEMU, x86-64 and AArch64 with the usual cards | pass; `porttest` skips there, whose cards have no `promisc` |
| QEMU, x86-64 with `QEMU_NIC=igb` | **the boot test fails**, by the AHCI disks alone (backlog DRV-45, the same on main); 560 self-tests, `net-harness` and `porttest` pass |
| Hyper-V, 2 CPUs, a network adapter with MAC address spoofing | 560 self-tests and `porttest` pass |

Before that, five runs in a row under Hyper-V passed the same, without the change in `ether_output`. `sh-test` fails on
Hyper-V at `lxswap`, which wants a second disk that this machine has not. `make cee-check`, `scripts/check-docs.py` and
the gate for C pass.

## Review

An independent reading found no defect on the ordinary paths and nine beside them; all are mended: the new bridge was
looked up again by name, where a card moved to another network meanwhile could give a wrong interface; a bridge stayed
when its last guest had left by another way than closing; netvsc's ids; a port read while its card was unplugged; frames
of a guest whose bridge had gone; the errno for a handle passed to another network; an address in use; and two weak
checks of `porttest`.

The pull request's review found two more, both mended: a card's bridge stayed when its last member was a veth that was
removed, or moved to another network (`test_netdev` had hidden the first by a second detach); and `porttest` emptied a
guest's queue until the network was quiet, which a busy one never is.

CeeVM's engine, the first program to use `/dev/net/port`, could not: CeeSafe's `File.writeAt` sets the file's position
before it writes, which the device refused. It takes that now, as `/dev/null` does, and `porttest` asks for it.

## Gaps

- No real `igb` card and no network but QEMU's and Hyper-V's has seen it.
- Wireless cards cannot: an access point takes one address from a station.
- `virtio-net` and `e1000e`, still C, and the other drivers have no `promisc` (NET-17).
