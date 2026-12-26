#!/usr/bin/env python3
"""Minimal Apple Device Tree (ADT) for the Raspberry Pi 4 loader.

The firmware gives the loader a flattened DTB; xnu only reads an ADT. This
builds the handful of nodes the BCM2711 (xnu BCM2837 board config) kernel asks for. Serialization
matches the ADT layout used by ios-sweet's tools/adt.py:

  node = {u32 nprops, u32 nchildren, props..., children...}
  prop = {char name[32], u32 size (bit31 = placeholder), value padded to 4}
"""
import struct


BCM283X_PERIPH_BASE = 0xFE000000
BCM283X_PERIPH_SIZE = 0x01800000
TIMEBASE_HZ = 54000000
SYSTIMER_GIC_ID = 97
CPU_RELEASE_PA = 0x80040   # loader/start.S cpu_release: one u64 per core


class Node:
    def __init__(self, name):
        self.name = name
        self.props = []        # (name, flags, bytes)
        self.children = []

    def prop(self, name, value):
        if isinstance(value, str):
            value = value.encode() + b'\0'
        elif isinstance(value, int):
            value = struct.pack('<Q', value)
        self.props.append((name, 0, value))
        return self

    def child(self, name):
        n = Node(name)
        self.children.append(n)
        return n


def serialize(node):
    out = bytearray(struct.pack('<II', len(node.props), len(node.children)))
    for name, flags, val in node.props:
        out += name.encode().ljust(32, b'\0')[:32]
        out += struct.pack('<I', len(val) | (flags << 31))
        out += val + b'\0' * (-len(val) & 3)
    for c in node.children:
        out += serialize(c)
    return bytes(out)


def build(dram_base, dram_size, cmdline='', ramdisk=None, sip0=None):
    """Return the ADT blob for a Pi 4 with RAM at [dram_base, dram_base + dram_size).

    ramdisk=(phys, size) adds /chosen/memory-map RAMDisk (two uintptr_t) for
    IOFindBSDRoot / the md driver (boot-arg rd=md0).
    sip0=N sets the System Integrity Protection flags (bsd/sys/csr.h) where Apple's boot policy has them; 0x7f is what
    `csrutil disable` sets. Without it csr_check() says SIP is on.
    """
    root = Node('device-tree')
    root.prop('name', 'device-tree')
    root.prop('compatible', 'raspberrypi,4-model-b')
    root.prop('model', 'Raspberry Pi 4 Model B')

    chosen = root.child('chosen')
    chosen.prop('name', 'chosen')
    chosen.prop('dram-base', dram_base)
    chosen.prop('dram-size', dram_size)
    chosen.prop('boot-args', cmdline)
    # 64 bytes, filled by the loader from the Pi's RNG before the kernel runs
    chosen.prop('random-seed', b'\x01' * 64)

    # IOPlatformUUID is a hash of these two. Without it gethostuuid() blocks for ever, and with it opendirectoryd and
    # configd. The unique id should be the board's serial number; here it is the same for every Pi.
    chosen.prop('chip-id', struct.pack('<I', 0x2711))
    chosen.prop('unique-chip-id', 0x2711000000000001)

    if sip0 is not None:
        asmb = chosen.child('asmb')
        asmb.prop('name', 'asmb')
        asmb.prop('lp-sip0', sip0)

    mmap = chosen.child('memory-map')
    mmap.prop('name', 'memory-map')
    if ramdisk:
        mmap.prop('RAMDisk', struct.pack('<2Q', *ramdisk))

    # pmap_compute_max_asids() looks up /defaults; its properties are optional.
    defaults = root.child('defaults')
    defaults.prop('name', 'defaults')
    # read by IOPMrootDomain: no idle sleep. The CPUs cannot be suspended (BCM2837CPU::haltCPU() panics), and macOS's
    # powerd puts an idle Mac to sleep after some minutes.
    defaults.prop('sleep-disabled', struct.pack('<I', 1))
    # The board's "xsmall" configuration caps vnodes at 1024 ("vnode: table is full"), far too few for macOS. This is
    # what XNU computes without the cap for 1.5 GB of memory (size / 64 KB + 1024).
    defaults.prop('kern.maxvnodes', struct.pack('<I', 25600))

    # pe_arm_get_soc_base_phys(): the SoC base is ranges[1] of arm-io (the parent
    # address). Zero there disables the platform setup, including the timebase.
    arm_io = root.child('arm-io')
    arm_io.prop('name', 'arm-io')
    arm_io.prop('device_type', 'arm-io')
    arm_io.prop('ranges', struct.pack('<3Q', 0x0, BCM283X_PERIPH_BASE, BCM283X_PERIPH_SIZE))
    # IOMobileFramebuffer.framework counts the displays here; without one WindowServer finds none
    # (the driver is iokit/Kernel/arm/BCM2711Display.cpp, which does not use the node).
    disp0 = arm_io.child('disp0')
    disp0.prop('name', 'disp0')
    disp0.prop('device_type', 'display-subsystem')

    # GIC-400: the BCM2711GIC driver reads the two base addresses (outside arm-io's ranges).
    gic = root.child('gic')
    gic.prop('name', 'gic')
    gic.prop('compatible', 'arm,gic-400')
    gic.prop('gic-dist-base', 0xFF841000)
    gic.prop('gic-cpu-base', 0xFF842000)

    # DWC2 USB controller (BCM2711USB): QEMU's USB devices; on a real Pi 4 only the USB-C connector.
    usb = root.child('usb')
    usb.prop('name', 'usb')
    usb.prop('compatible', 'brcm,bcm2708-usb')
    usb.prop('usb-base', 0xFE980000)
    gpu = root.child('gpu')
    gpu.prop('name', 'gpu')
    gpu.prop('compatible', 'brcm,2711-v3d')
    gpu.prop('gpu-base', 0xFEC00000)

    # What macOS shows in "About This Mac": Apple's machines describe themselves in /product.
    product = root.child('product')
    product.prop('name', 'product')
    product.prop('product-name', 'Raspberry Pi 4 Model B')
    product.prop('product-description', 'Raspberry Pi 4 Model B')
    product.prop('marketing-soc-name', 'Broadcom BCM2711')
    product.prop('product-soc-name', 'Broadcom BCM2711')

    # BCM2835 system timer: first consumer of a GIC interrupt (BCM2711SysTimer).
    # GIC id = 96 + VideoCore IRQ 1 (match register 1), as in bcm2711.dtsi (GIC_SPI 0x41).
    timer = root.child('timer')
    timer.prop('name', 'timer')
    timer.prop('compatible', 'brcm,bcm2835-system-timer')
    timer.prop('sys-timer-base', 0xFE003000)
    timer.prop('sys-timer-irq', struct.pack('<I', SYSTIMER_GIC_ID))

    # pe_identify_machine(): a running CPU supplies the timebase frequency.
    cpus = root.child('cpus')
    cpus.prop('name', 'cpus')
    cpu0 = cpus.child('cpu0')
    cpu0.prop('name', 'cpu0')
    cpu0.prop('device_type', 'cpu')
    cpu0.prop('compatible', 'arm,cortex-a72')
    cpu0.prop('state', 'running')
    cpu0.prop('reg', struct.pack('<I', 0))
    cpu0.prop('timebase-frequency', struct.pack('<I', TIMEBASE_HZ))

    # Cores 1-3 wait in the loader's holding pen (loader/start.S); the kernel (BCM2837CPU)
    # starts one by writing its entry address to cpu-release-addr. reg = MPIDR Aff0, which
    # is also the core's GIC-400 CPU interface number. cpus=N on the command line limits them.
    for n in range(1, 4):
        c = cpus.child('cpu%d' % n)
        c.prop('name', 'cpu%d' % n)
        c.prop('device_type', 'cpu')
        c.prop('compatible', 'arm,cortex-a72')
        c.prop('state', 'waiting')
        c.prop('reg', struct.pack('<I', n))
        c.prop('timebase-frequency', struct.pack('<I', TIMEBASE_HZ))
        c.prop('cpu-release-addr', CPU_RELEASE_PA + 8 * n)

    return serialize(root)
