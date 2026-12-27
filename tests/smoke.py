"""Run against the Pico 2 W Release ELF. No physical device is accessed."""
from pathlib import Path
import struct
import sys
import zlib

from elftools.elf.elffile import ELFFile
from unicorn import Uc, UC_ARCH_ARM, UC_HOOK_CODE, UC_MODE_MCLASS, UC_MODE_THUMB
from unicorn.arm_const import UC_ARM_REG_LR, UC_ARM_REG_PC, UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_SP

STACK = 0x20081000
STOP = 0x103FFFF0
BUF = 0x20070000
SETTINGS = 0x103FC000  # 4 MiB Pico 2 W with SDK 2.3.1
DS4, DS5 = 1, 2
COLORS = (b"\x00\xff\x00", b"\x00\x00\xff", b"\xff\x00\x00")
INTERVALS = (4, 2, 1)
ON_INPUT = "_Z10on_bt_data12CHANNEL_TYPEPht"
MODE = "_ZN12_GLOBAL__N_14modeE"

cpu = Uc(UC_ARCH_ARM, UC_MODE_THUMB | UC_MODE_MCLASS)
cpu.mem_map(0x10000000, 0x400000)
cpu.mem_map(0x20000000, 0x90000)
cpu.mem_map(0x40000000, 0x200000)
cpu.mem_write(SETTINGS, b"\xff" * 4096)

with Path(sys.argv[1] if len(sys.argv) > 1 else "build/DualBridgePico.elf").open("rb") as file:
    elf = ELFFile(file)
    for segment in elf.iter_segments():
        if segment["p_type"] == "PT_LOAD" and segment["p_filesz"]:
            cpu.mem_write(segment["p_vaddr"], segment.data())
    sym = {s.name: s["st_value"] for s in elf.get_section_by_name(".symtab").iter_symbols()}


def call(name, *args):
    for i, value in enumerate(args[:4]):
        cpu.reg_write(UC_ARM_REG_R0 + i, value)
    for i, value in enumerate(args[4:]):
        cpu.mem_write(STACK + 4 * i, struct.pack("<I", value))
    cpu.reg_write(UC_ARM_REG_SP, STACK)
    cpu.reg_write(UC_ARM_REG_LR, STOP | 1)
    cpu.emu_start(sym[name] | 1, STOP, count=100000)
    assert cpu.reg_read(UC_ARM_REG_PC) == STOP, name
    return cpu.reg_read(UC_ARM_REG_R0)


def mock(name, fn):
    def intercept(machine, address, size, data):
        result = fn(machine.reg_read(UC_ARM_REG_R0), machine.reg_read(UC_ARM_REG_R1))
        machine.reg_write(UC_ARM_REG_R0, result)
        machine.reg_write(UC_ARM_REG_PC, machine.reg_read(UC_ARM_REG_LR))

    address = sym[name] & ~1
    return cpu.hook_add(UC_HOOK_CODE, intercept, begin=address, end=address)


def byte(name, value):
    cpu.mem_write(sym[name], bytes([value]))


def select(model, mode):
    byte("model", model)
    byte(MODE, mode)


def check_codec_wake():
    # Run before the radio mocks so queue_try_add and the SDK semaphore
    # execute in the ELF. Use tiny test frames and stub out codec processing.
    sem = sym["_ZL10codec_work"]
    enqueue = "_Z13codec_enqueueP7queue_tPKv"
    drain = "_ZL18drain_codec_queuesv"
    ds4 = (sym["_ZN3ds410audio_fifoE"], sym["_ZN3ds4L12mic_sbc_fifoE"])
    ds5 = (sym["audio_fifo"], sym["mic_fifo"])
    byte("_ZN3ds4L11core1_readyE", 1)
    # SDK semaphore_t and queue_t with zeroed software spinlocks in SRAM.
    cpu.mem_write(sem, struct.pack("<Ihh", BUF + 256, 0, 1))
    outputs = tuple(sym[name] for name in ("_ZN3ds48sbc_fifoE", "_ZN3ds4L12mic_pcm_fifoE",
                                           "audio_spk_fifo", "mic_decode_fifo", "haptics_fifo"))
    for i, queue in enumerate(ds4 + ds5 + outputs):
        cpu.mem_write(queue, struct.pack("<IIHHHH", BUF + 260 + i * 4, BUF + 300 + i * 16, 0, 0, 4, 3))

    def permits():
        return int.from_bytes(cpu.mem_read(sem + 4, 2), "little")

    seen = []

    def consume(queue, dest):
        # Advance the ring, then report no data to skip actual SBC/Opus calls.
        seen.append(queue)
        read = int.from_bytes(cpu.mem_read(queue + 10, 2), "little")
        cpu.mem_write(queue + 10, struct.pack("<H", (read + 1) % 4))
        return 0

    hook = mock("queue_try_remove", consume)
    for pad, (speaker, mic) in ((DS4, ds4), (DS5, ds5)):
        select(pad, 1)
        for burst in ([mic], [speaker], [speaker, speaker, mic]):
            assert permits() == 0
            for queue in burst:
                assert call(enqueue, queue, BUF) == 1
            assert permits() == 1
            call("sem_acquire_blocking", sem)
            seen.clear()
            call(drain)
            assert seen == (burst if len(burst) == 1 else [speaker, mic, speaker])
            assert permits() == 0
    # A second frame arriving after wake leaves one extra permit, not
    # a second copy of either frame.
    seen.clear()
    assert call(enqueue, ds5[0], BUF) == 1
    call("sem_acquire_blocking", sem)
    assert call(enqueue, ds5[1], BUF) == 1
    call(drain)
    assert seen == list(ds5) and permits() == 1
    call("sem_acquire_blocking", sem)
    call(drain)
    assert seen == list(ds5) and permits() == 0
    cpu.hook_del(hook)

    # Disconnect with DualSense audio queued. Only the new pad's mic should run.
    assert call(enqueue, ds5[0], BUF) == 1
    select(0, 1)
    call("_Z16audio_disconnectv")
    assert call(enqueue, ds4[1], BUF) == 0
    call("sem_acquire_blocking", sem)
    call(drain)
    assert call("queue_try_remove", ds5[0], BUF) == 0
    select(DS4, 1)
    seen.clear()
    hook = mock("queue_try_remove", consume)
    assert call(enqueue, ds4[1], BUF) == 1
    call("sem_acquire_blocking", sem)
    call(drain)
    assert seen == [ds4[1]] and permits() == 0
    cpu.hook_del(hook)

    # Use full-size rings and the real SBC encoder to detect filter history
    # leaking into the first silent block of the next controller session.
    pcm, sbc = ds4[0], outputs[0]
    cpu.mem_write(pcm, struct.pack("<IIHHHH", BUF + 260, BUF + 4096, 0, 0, 512, 3))
    cpu.mem_write(sbc, struct.pack("<IIHHHH", BUF + 276, BUF + 8192, 0, 0, 112, 3))
    call("_ZN3ds410codec_initEv")

    def encode(block):
        cpu.mem_write(BUF + 512, block)
        assert call(enqueue, pcm, BUF + 512)
        call("sem_acquire_blocking", sem)
        call(drain)
        assert call("queue_try_remove", sbc, BUF + 1024)
        return bytes(cpu.mem_read(BUF + 1024, 112))

    silence = bytes(512)
    baseline = encode(silence)
    assert baseline[:3] == b"\x9c\x75\x19"
    assert encode(struct.pack("<hh", 25000, -25000) * 128) != baseline
    select(0, 1)
    call("_Z16audio_disconnectv")
    call("sem_acquire_blocking", sem)
    call(drain)
    select(DS4, 1)
    assert encode(silence) == baseline, "SBC history survived disconnect"
    print("DS4: first silent SBC frame after reconnect matches cold start")

    for queue in ds4 + ds5 + outputs:
        cpu.mem_write(queue, bytes(16))
    # Keep the semaphore initialized for the disconnect tests below.
    byte("_ZN3ds4L11core1_readyE", 0)
    print("DS4 and DS5: codec wake, burst draining and handoff OK")


def capture(queue, ptr):
    # GCC can inline bt_write. Capture the completed send_element either way.
    size = struct.unpack("<I", cpu.mem_read(ptr + 672, 4))[0]
    assert 5 <= size <= 672
    frame = bytes(cpu.mem_read(ptr, size))
    assert frame[0] == 0xA2
    assert zlib.crc32(frame[:-4]) == int.from_bytes(frame[-4:], "little")
    sent.append(frame[1:])
    # Simulate a full queue instead of starting the BTstack radio pump.
    return 0


def allocate(size, unused):
    global heap
    ptr = heap
    heap += (size + 7) & ~7
    assert heap < BUF
    return ptr


button_pressed = False
button_read_ok = True


def flash_execute(callback, page):
    if callback == sym["_ZL14button_read_cbPv"]:
        if not button_read_ok:
            return 1
        cpu.mem_write(page, bytes([button_pressed]))
        return 0
    # Keep the firmware's actual serialization, readback and CRC validation.
    if flash_ok:
        cpu.mem_write(SETTINGS, bytes(cpu.mem_read(page, 256)))
    return 0 if flash_ok else 1


heap = 0x20040000
sent = []
flash_ok = True
for key in ["__wrap_puts", "__wrap_printf", "puts", "printf", "stdio_puts", "stdio_printf",
            "_ZdlPv", "_ZdlPvj", "_ZN3ds45beginEv", "_Z13usb_reconnectv"]:
    if key in sym:
        mock(key, lambda a, b: 0)

mock("_Znwj", allocate)
mock("flash_safe_execute", flash_execute)
check_codec_wake()
mock("queue_try_add", capture)
call("_GLOBAL__sub_I_bt_inquiring")
# Avoid rehashing, which otherwise needs the RP2350 double coprocessor.
cpu.mem_write(sym["feature_data"] + 20, struct.pack("<I", 100))
cpu.mem_write(sym["_ZL16bt_data_callback"], struct.pack("<I", sym[ON_INPUT] | 1))
for cid, label in [(1, "_ZL15hid_control_cid"), (2, "_ZL17hid_interrupt_cid")]:
    cpu.mem_write(sym[label], struct.pack("<H", cid))
handler = next(k for k in sym if "l2cap_packet_handler" in k and k.startswith("_ZL"))


def packet(cid, data):
    cpu.mem_write(BUF, data)
    call(handler, 6, cid, BUF, len(data))


def check_descriptors(model, jack=False, edge=False):
    byte("_ZN3ds413audio_exposedE", jack)
    byte("is_dse", edge)
    for mode, interval in enumerate(INTERVALS):
        select(model, mode)
        device = cpu.mem_read(call("tud_descriptor_device_cb"), 18)
        vid, pid = struct.unpack_from("<HH", device, 8)
        expected = 0x09CC if model == DS4 else (0x0DF2 if edge else 0x0CE6)
        assert (vid, pid) == (0x054C, expected)
        names = {0x09CC: "Wireless Controller", 0x0CE6: "DualSense Wireless Controller",
                 0x0DF2: "DualSense Edge Wireless Controller"}
        for idx, text in [(1, "Sony Interactive Entertainment"), (2, names[pid])]:
            addr = call("tud_descriptor_string_cb", idx, 0x0409)
            encoded = text.encode("utf-16le")
            assert cpu.mem_read(addr, len(encoded) + 2) == bytes([len(encoded) + 2, 3]) + encoded
        assert call("tud_descriptor_string_cb", 3, 0x0409) == 0
        addr = call("tud_descriptor_configuration_cb", 0)
        length = struct.unpack("<H", cpu.mem_read(addr + 2, 2))[0]
        data = cpu.mem_read(addr, length)
        assert data[4] == (1 if model == DS4 and not jack else 4)
        i, hidlen = 0, 0
        hid = False
        endpoints, audio, classes = [], [], []
        while i < length:
            size, kind = data[i:i + 2]
            assert size > 1 and i + size <= length
            if kind == 4:
                classes.append(data[i + 5])
                hid = data[i + 5] == 3
            if kind == 5:
                if hid:
                    endpoints.append(data[i + 6])
                else:
                    audio.append(struct.unpack_from("<H", data, i + 4)[0])
            if kind == 33:
                hidlen = struct.unpack_from("<H", data, i + 7)[0]
            i += size
        assert classes.count(3) == 1 and set(classes) <= {1, 3}
        assert endpoints == [interval, interval]
        assert audio == ([392, 196] if model == DS5 else ([132, 34] if jack else []))
        assert hidlen == (507 if model == DS4 else (405 if edge else 289))
        report = cpu.mem_read(call("tud_hid_descriptor_report_cb", 0), hidlen)
        assert report[-1] == 0xC0
        for rid in range(0xF6, 0xFC):
            assert bytes([0x85, rid]) not in report
            assert call("tud_hid_get_report_cb", 0, rid, 3, BUF, 63) == 0
            sent.clear()
            cpu.mem_write(BUF, bytes([1]) + bytes(62))
            call("tud_hid_set_report_cb", 0, rid, 3, BUF, 63)
            assert not sent and call("_Z16rate_interval_msv") == interval
    print(f"USB {pid:04X} jack={jack}: HID, audio and all polling intervals OK")


def check_input_output(model):
    assert cpu.mem_read(sym["model"], 1) == bytes([model])
    payload = bytes(range(20)) + bytes(43)
    if model == DS4:
        header, target, rid, out_id, size = b"\xa1\x11\xc0\0", "_ZL4pad4", 5, 0x11, 31
    else:
        header, target, rid, out_id, size = b"\xa1\x31\x01", "interrupt_in_data", 2, 0x31, 47
    cpu.mem_write(BUF, header + payload + bytes(13))
    call(ON_INPUT, 0, BUF, 79)
    assert cpu.mem_read(sym[target], 63) == payload
    for ctrl in (False, True):
        data = bytes([0, 0, 50, 80]) + bytes(size - 4)
        cpu.mem_write(BUF, data if ctrl else bytes([rid]) + data)
        sent.clear()
        call("tud_hid_set_report_cb", 0, rid if ctrl else 0, 2 if ctrl else 0, BUF, size if ctrl else size + 1)
        assert sent[-1][0] == out_id and sent[-1][5:7] == data[2:4]
    print(f"Model {model}: input and both rumble output paths OK")


def check_volume():
    select(DS5, 1)
    # UAC1 SET_CUR, volume control, master channel. Values use 1/256 dB.
    for entity, cases in (
        (2, [(-128, -100), (-100, -100), (-12.5, -12.5), (0, 0), (12, 0)]),
        (5, [(-10, 0), (0, 0), (24, 24), (48, 48), (100, 48)]),
    ):
        for requested, expected in cases:
            cpu.mem_write(BUF, struct.pack("<BBHHHh", 0x21, 1, 0x0200, entity << 8, 2, int(requested * 256)))
            sent.clear()
            assert call("tud_audio_set_req_entity_cb", 0, BUF, BUF + 8)
            speaker, mic = struct.unpack("<ff", cpu.mem_read(sym["volume"], 8))
            stored = speaker if entity == 2 else mic
            assert stored == expected, (entity, requested, stored)
            assert len(sent) == 1 and sent[0][0] == 0x32
            if entity == 2:
                assert sent[0][8:10] == bytes([int(100 + expected)] * 2)
            else:
                assert sent[0][10] == expected
    print("DualSense: speaker, headphone and microphone volume limits OK")


def check_rate_duration(model, mode, restore, seconds):
    offset = 8 if model == DS4 else 48
    for tick in range(seconds * 10):
        assert sent[-1][offset:offset + 3] == COLORS[mode]
        count = len(sent)
        call("_Z9rate_tickv")
        if (tick + 1) % 10 == 0:
            assert len(sent) == count + 1
    assert sent[-1][offset:offset + 3] == restore


def check_display(model, mode):
    select(0, mode)
    sent.clear()
    call("_Z10rate_resetv")
    packet(1, b"\xa3\x05" + bytes(range(40)))
    assert cpu.mem_read(sym["model"], 1) == bytes([0])
    if model == DS4:
        packet(2, b"\xa1\x11\xc0\0" + bytes(range(63)) + bytes(12))
        assert call("tud_hid_get_report_cb", 0, 2, 3, BUF, 36) == 36
        assert cpu.mem_read(BUF, 36) == bytes([0, 1, 2, 3, 4, 5, 6, 7, 12, 13, 8, 9, 14, 15, 10, 11]) + bytes(range(16, 36))
    else:
        packet(1, b"\xa3\x20" + bytes(63))
    assert cpu.mem_read(sym["model"], 1) == bytes([model])
    check_rate_duration(model, mode, bytes([32, 32, 32]), 6)
    call("_Z9rate_showv")
    data = bytearray(47)
    data[2:4] = b"xy"
    if model == DS4:
        data[0] = 6
        data[8:10] = bytes([5, 12])
        rgb = 5
    else:
        data[1] = 4
        rgb = 44
    data[rgb:rgb + 3] = b"abc"
    cpu.mem_write(BUF, bytes(data))
    call("_Z15rate_filter_ds4Ph" if model == DS4 else "_Z11rate_filterR12SetStateData", BUF)
    assert cpu.mem_read(BUF + rgb, 3) == COLORS[mode]
    assert cpu.mem_read(BUF + 2, 2) == b"xy"
    check_rate_duration(model, mode, b"abc", 4)
    if model == DS4:
        assert sent[-1][11:13] == bytes([5, 12])
    print(f"Model {model}: 6s on connect, 4s on check and restore OK at {1000 // INTERVALS[mode]} Hz")


def check_settings(model):
    global flash_ok
    select(model, 1)
    call("_Z10rate_resetv")
    for flash_ok, expected in [(False, 1), (True, 2), (True, 0), (True, 1)]:
        sent.clear()
        call("_Z10rate_cyclev")
        assert call("_Z16rate_interval_msv") == INTERVALS[expected]
        if not flash_ok:
            assert not sent
            continue
        check_rate_duration(model, expected, bytes([32, 32, 32]), 4)
        record = cpu.mem_read(SETTINGS, 12)
        assert struct.unpack("<III", record) == (0x33524244, expected, zlib.crc32(record[:8]))
        byte(MODE, 0)
        call("_Z9rate_initv")
        assert call("_Z16rate_interval_msv") == INTERVALS[expected]
    cpu.mem_write(SETTINGS + 4, bytes(4))  # invalidate CRC
    assert call("_Z9load_ratev") == 1
    print(f"Model {model}: save, reload, failed save and invalid CRC OK")


def check_handoff():
    global button_read_ok
    # Feed Bluetooth events and BOOTSEL levels to the compiled handlers.
    hci = next(k for k in sym if k.startswith("_ZL") and "hci_packet_handler" in k)
    events = []
    now = 100
    hci_status = 0

    def timer(a, b):
        cpu.reg_write(UC_ARM_REG_R1, 0)
        return now

    def event(callback, code, payload):
        data = bytes([code, len(payload)]) + payload
        cpu.mem_write(BUF, data)
        call(callback, 4, 0, BUF, len(data))

    def observe(name):
        def record(a, b):
            events.append((name, a))
            return hci_status if name == "hci_send_cmd" else 0
        mock(name, record)

    mock("time_us_64", timer)
    for name in ("gap_disconnect", "gap_connectable_control", "gap_discoverable_control",
                 "gap_inquiry_start", "gap_inquiry_stop", "gap_request_security_level",
                 "hci_send_cmd", "tud_disconnect", "l2cap_create_channel", "sdp_client_query_uuid16"):
        observe(name)
    for name in ("tud_suspended", "cyw43_arch_gpio_put",
                 "l2cap_send", "l2cap_get_remote_mtu_for_local_cid", "hci_usable_acl_packet_types"):
        mock(name, lambda a, b: 0)
    mock("l2cap_can_send_packet_now", lambda a, b: 1)

    # Use the real queue removal code during disconnect. No payload storage
    # is needed for discarded frames. Seed both directions on each handoff.
    audio_queues = {
        DS4: ("_ZN3ds410audio_fifoE", "_ZN3ds4L12mic_sbc_fifoE",
              "_ZN3ds48sbc_fifoE", "_ZN3ds4L12mic_pcm_fifoE"),
        DS5: ("audio_fifo", "mic_fifo", "audio_spk_fifo", "mic_decode_fifo", "haptics_fifo"),
    }
    for i, name in enumerate(audio_queues[DS4] + audio_queues[DS5] + ("send_fifo",)):
        cpu.mem_write(sym[name], struct.pack("<IIHHHH", BUF + 512 + 4 * i, 0, 0, 0, 4, 3))

    click, poll = "_Z23bt_bootsel_click_actionv", "_Z10probe_taskv"
    ds4, ds5 = bytes(range(1, 7)), bytes(range(7, 13))
    request = bytes([8, 5, 0, 1])  # peripheral, ACL
    select(DS5, 1)
    cpu.mem_write(sym["_ZL10acl_handle"], struct.pack("<H", 7))

    def button(pressed, ms=100):
        global button_pressed
        nonlocal now
        button_pressed = pressed
        assert ms % 5 == 0
        for _ in range(0, ms, 5):
            now += 5_000
            call("_Z12button_checkv")

    # Cover one full cycle of the 25 ms idle and 10 ms active polls.
    for pad in (DS5, DS4):
        for phase in range(0, 50, 5):
            select(pad, 1)
            button(False, 175 + phase)
            button(True, 40)
            button(False, 40)
            button(True, 40)
            button(False, 705 - phase)
            assert not events, (pad, phase, events)
            assert call("_Z16rate_interval_msv") == 1, (pad, phase)
    print("BOOTSEL: fast double taps cycle the rate without disconnecting either pad")

    # Ignore a 5 ms bounce and accept a deliberate 200 ms gap.
    for gap in (5, 200):
        select(DS5, 1)
        button(True, 80)
        button(False, gap)
        button(True, 120)
        if gap == 5:
            button(False, 60)
            button(True, 60)
        button(False, 600)
        assert not events and call("_Z16rate_interval_msv") == 1
    select(DS5, 1)

    # Hold actions must fire once. Mock the destructive action and the
    # display, and verify that the display clock still ticks at 10 Hz.
    actions, ticks = [], []
    hooks = [
        mock("_Z9rate_showv", lambda a, b: actions.append("display") or 0),
        mock("_Z22bt_bootsel_hold_actionv", lambda a, b: actions.append("clear") or 0),
        mock("_Z9rate_tickv", lambda a, b: ticks.append(now) or 0),
    ]
    button(True, 300)
    button_read_ok = False
    button(True, 50)  # failed reads must not split a hold into two clicks
    button_read_ok = True
    button(True, 650)
    assert actions == ["display"] and len(ticks) == 10
    button(False, 600)
    cpu.mem_write(sym["_ZL17hid_interrupt_cid"], bytes(2))
    button(True, 7995)
    assert actions == ["display"]
    button(True, 200)
    button(False, 600)
    assert actions == ["display", "clear"] and not events
    cpu.mem_write(sym["_ZL17hid_interrupt_cid"], struct.pack("<H", 2))
    for hook in hooks:
        cpu.hook_del(hook)
    print("BOOTSEL: debounce, deliberate double taps, hold thresholds and display cadence OK")

    def switch(handle):
        pad = cpu.mem_read(sym["model"], 1)[0]
        for name in audio_queues[pad]:
            cpu.mem_write(sym[name] + 8, struct.pack("<HH", 2, 0))
        button(True)
        button(False, 600)
        assert events[-1] == ("gap_disconnect", handle)
        event(hci, 0x05, struct.pack("<BHB", 0, handle, 0x16))  # disconnect complete
        sem = sym["_ZL10codec_work"]
        assert cpu.mem_read(sem + 4, 2) == b"\x01\x00", "disconnect must wake the codec worker"
        call("sem_acquire_blocking", sem)
        call("_ZL18drain_codec_queuesv")
        for name in audio_queues[pad]:
            write, read = struct.unpack("<HH", cpu.mem_read(sym[name] + 8, 4))
            assert write == read, name
        assert ("gap_connectable_control", 1) in events
        assert not any(name == "gap_inquiry_start" for name, _ in events)
        events.clear()

    def open_hid(addr, handle, pairing):
        event(hci, 0x03, struct.pack("<BH", 0, handle) + addr + b"\x01\x00")
        assert ("gap_request_security_level", handle) in events
        call(click)  # second tap while the HID channels are still opening
        assert not any(name == "gap_inquiry_start" for name, _ in events)
        event(hci, 0x06, struct.pack("<BH", 0, handle))  # authentication complete
        event(hci, 0x08, struct.pack("<BHB", 0, handle, 1))  # encryption on
        for cid, psm in ((1, 0x11), (2, 0x13)):
            event(handler, 0x70, b"\0" + addr + struct.pack("<HHH", handle, psm, cid) + bytes(12))
        assert sum(name == "l2cap_create_channel" for name, _ in events) == (2 if pairing else 0)
        assert not any(name == "hci_send_cmd" for name, _ in events)

    def connect(addr, handle, pad, pairing=False, early_input=False):
        open_hid(addr, handle, pairing)
        packet(1, b"\xa3\x05" + bytes(range(40)))
        if pad == DS4:
            packet(2, b"\xa1\x11\xc0\0" + bytes(range(63)) + bytes(12))
        else:
            if early_input:
                # The DualSense can start streaming before feature 0x20 arrives.
                packet(2, b"\xa1\x31\x01" + bytes(7) + b"\x28" + bytes(68))
            packet(1, b"\xa3\x20" + bytes(63))
        assert cpu.mem_read(sym["model"], 1) == bytes([pad])
        assert ("gap_connectable_control", 0) in events
        events.clear()

    def stale_input(pad):
        nonlocal now
        header = b"\xa1\x11\xc0\0" if pad == DS4 else b"\xa1\x31\x01"
        target = sym["_ZL4pad4" if pad == DS4 else "interrupt_in_data"]
        held = bytearray([0x47] * 63)
        held[9] = 0xf7  # Edge paddles and function buttons
        held[32] = 1
        held[53] = 0
        cpu.mem_write(BUF, header + bytes(held))
        call(ON_INPUT, 0, BUF, len(header) + 63)
        now += 499_999
        call(poll)
        assert cpu.mem_read(target, 63) == held
        call(ON_INPUT, 0, BUF, len(header) + 62)  # short packet cannot extend the timer
        now += 1
        call(poll)
        neutral = cpu.mem_read(target, 63)
        assert neutral[:4] == b"\x80" * 4
        if pad == DS4:
            assert neutral[4:9] == bytes([8, 0, 0x44, 0, 0])
            assert neutral[12:18] == bytes(6) and neutral[29] == held[29]
            assert neutral[34] & neutral[38] & 0x80
        else:
            assert neutral[4:10] == bytes([0, 0, held[6], 8, 0, 0])
            assert neutral[15:21] == bytes(6) and neutral[52] == held[52]
            assert neutral[32] & neutral[36] & 0x80
        now += 31_000_000
        call(poll)
        assert not events and cpu.mem_read(target, 63) == neutral
        call(ON_INPUT, 0, BUF, len(header) + 63)
        assert cpu.mem_read(target, 63) == held

    switch(7)
    now += 1_000_000
    call(poll)
    event(hci, 0x04, ds4 + request)
    call(click)  # incoming request received, connection not yet established
    assert not events, events
    # A click that began while waiting must not disconnect the newly arrived pad.
    button(True)
    button(False)
    connect(ds4, 8, DS4)
    button(False, 500)
    assert not events, events
    now += 6_000_000
    call(poll)
    event(hci, 0xdd, b"\0")  # delayed GAP and raw HCI inquiry completion
    event(hci, 0x01, b"\0")
    event(hci, 0x05, struct.pack("<BHB", 0, 7, 0x16))  # stale disconnect
    assert not events, events
    check_input_output(DS4)
    stale_input(DS4)

    switch(8)
    # A failed connection should leave the fallback scan scheduled.
    event(hci, 0x04, ds5 + request)
    event(hci, 0x03, b"\x04\0\0" + ds5 + b"\x01\0")
    now += 5_100_000
    call(poll)
    assert events == [("gap_inquiry_start", 30)], events
    events.clear()
    event(hci, 0x04, ds5 + request)
    events.clear()
    # Inquiry became active only after the incoming connection request.
    event(hci, 0x0f, b"\0\x01\x01\x04")
    assert any(name == "gap_inquiry_stop" for name, _ in events)
    event(hci, 0xdd, b"\0")
    connect(ds5, 9, DS5, early_input=True)
    now += 499_999
    call(poll)
    assert cpu.mem_read(sym["interrupt_in_data"] + 7, 1) == b"\x28"
    now += 1
    call(poll)
    assert cpu.mem_read(sym["interrupt_in_data"] + 7, 1) == b"\x08"
    check_input_output(DS5)
    stale_input(DS5)
    print("DS4 and DS5: stale inputs released at 500 ms and live input restored")

    # A paired DS4 can also reconnect while the radio is already scanning.
    switch(9)
    now += 5_100_000
    call(poll)
    event(hci, 0x0f, b"\0\x01\x01\x04")
    event(hci, 0x04, ds4 + request)
    assert any(name == "gap_inquiry_stop" for name, _ in events)
    event(hci, 0xdd, b"\0")
    events.clear()
    connect(ds4, 10, DS4)

    # A fresh pairing gets exactly one outgoing connection, even if both
    # discovery completion events arrive. Only this path initiates HID.
    switch(10)
    call(click)  # explicit scan while disconnected
    event(hci, 0x0f, b"\0\x01\x01\x04")
    event(hci, 0xdc, ds5 + bytes(18) + b"\x09DualSense")
    assert any(name == "gap_inquiry_stop" for name, _ in events)
    event(hci, 0xdd, b"\0")
    event(hci, 0x01, b"\0")
    assert [arg for name, arg in events if name == "hci_send_cmd"] == [sym["hci_create_connection"]]
    events.clear()
    connect(ds5, 11, DS5, pairing=True)
    print("DS5 -> DS4 -> DS5: reconnect, delayed discovery, late events and fresh pairing OK")

    def check_suspend(handle):
        nonlocal now
        task = "_Z16usb_suspend_taskv"
        # A transient suspend must be cancelled by resume.
        call("tud_suspend_cb", 0)
        now += 6_999_999
        call(task)
        call("tud_resume_cb")
        now += 1
        call(task)
        assert not events, events
        # A sustained suspend should request exactly one disconnect at 7 s.
        call("tud_suspend_cb", 0)
        now += 6_999_999
        call(task)
        assert not events, events
        now += 1
        call(task)
        call(task)
        assert events == [("gap_disconnect", handle)], events
        event(hci, 0x05, struct.pack("<BHB", 0, handle, 0x16))
        events.clear()
        # Suspend with no pad, then connect one before the old timeout.
        call("tud_suspend_cb", 0)

    for handle, addr, pad in ((11, ds4, DS4), (12, ds5, DS5)):
        check_suspend(handle)
        event(hci, 0x04, addr + request)
        connect(addr, handle + 1, pad)
        now += 7_000_000
        call("_Z16usb_suspend_taskv")
        assert not events, events
        call("tud_resume_cb")
    print("DS4 and DS5: startup suspend, resume and 7-second disconnect OK")

    sdp = next(k for k in sym if "sdp_device_id_packet_handler" in k and k.startswith("_ZL"))

    def inquiry(addr, name, cod):
        # GAP inquiry result includes a 24-bit class and a length-prefixed EIR name.
        event(hci, 0xdc, addr + b"\0" + cod.to_bytes(3, "little") + bytes(14) + bytes([len(name)]) + name)

    switch(13)
    other = bytes(range(13, 19))
    for addr, name, cod, vendor, product, accept in (
        (other, b"Other", 0x2508, 0x1234, 0x0DF2, False),
        (ds4, b"Wireless Controller", 0x0500, 0x054C, 0x05C4, True),
        (ds4, b"", 0x2508, 0x054C, 0x09CC, True),
        (ds5, b"Slot 1", 0x2508, 0x054C, 0x0CE6, True),
        (other, b"Other", 0x2508, 0x054C, 0xFFFF, False),
        (ds5, b"Slot 2", 0x2508, 0x054C, 0x0DF2, True),
    ):
        call(click)
        events.clear()
        inquiry(addr, b"Keyboard", 0x0540)
        inquiry(addr, b"", 0x0500)
        assert not events, events
        inquiry(addr, name, cod)
        assert any(key == "gap_inquiry_stop" for key, _ in events)
        event(hci, 0xdd, b"\0")
        event(hci, 0x03, struct.pack("<BH", 0, 14) + addr + b"\x01\0")
        assert ("sdp_client_query_uuid16", sym[sdp]) in events
        assert not any(key == "gap_request_security_level" for key, _ in events)
        events.clear()
        for attribute, value in ((0x0201, vendor), (0x0202, product), (0x0205, 2)):
            for offset, part in enumerate(struct.pack(">BH", 0x09, value)):
                event(sdp, 0x94, struct.pack("<HHHHB", 0, attribute, 3, offset, part))
        event(sdp, 0x91, b"\0")
        expected = "gap_request_security_level" if accept else "gap_disconnect"
        assert events == [(expected, 14)], (name, events)
        event(hci, 0x05, struct.pack("<BHB", 0, 14, 0x16))
        events.clear()
        if not accept:
            now += 4_999_999
            call(poll)
            assert not events, events
            now += 1
            call(poll)
            inquiry(addr, name, cod)
            assert events == [("gap_inquiry_start", 30)], events
    print("SDP: DS4 v1/v2, DualSense and Edge accepted, unrelated devices rejected")

    # Both HID channels open, but the pad never identifies itself. The
    # shorter probe timeout fires before the connection watchdog.
    call(click)
    inquiry(ds5, b"DualSense", 0x2508)
    event(hci, 0xdd, b"\0")
    events.clear()
    open_hid(ds5, 15, pairing=True)
    events.clear()

    def advance_probe(us):
        nonlocal now
        now += us
        # time_reached reads RP2350 TIMER0 directly, bypassing time_us_64.
        cpu.mem_write(0x400B0024, struct.pack("<II", now >> 32, now & 0xffffffff))
        call(poll)

    for delay in (200_000, 700_000, 700_000, 699_999):
        advance_probe(delay)
        assert not events, events
    advance_probe(1)
    assert events == [("gap_disconnect", 15)], events
    event(hci, 0x05, struct.pack("<BHB", 0, 15, 0x16))
    events.clear()
    advance_probe(4_999_999)
    assert not events, events
    advance_probe(1)
    call(poll)
    assert events == [("gap_inquiry_start", 30)], events
    events.clear()
    print("Bluetooth: identification timeout restarts discovery after five seconds OK")

    for pairing, timeout in ((True, 30_000_000), (False, 10_000_000)):
        if pairing:
            call(click)
            inquiry(ds5, b"DualSense", 0x2508)
            events.clear()
            hci_status = 0x0c  # command disallowed while HCI is busy
            event(hci, 0xdd, b"\0")
            hci_status = 0
            now += 9_999
            call(poll)
            assert events == [("hci_send_cmd", sym["hci_create_connection"])]
            now += 1
            call(poll)
            assert events == [("hci_send_cmd", sym["hci_create_connection"])] * 2
            events.clear()
            connect(ds5, 15, DS5, pairing=True)  # identified, no state report
        else:
            event(hci, 0x04, ds5 + request)
            event(hci, 0x03, struct.pack("<BH", 0, 15) + ds5 + b"\x01\0")
            events.clear()  # stalled before HID opens
        now += timeout - 1
        call(poll)
        assert not events, events
        now += 1
        call(poll)
        call(poll)
        assert events == [("gap_disconnect", 15)], events
        event(hci, 0x05, struct.pack("<BHB", 0, 15, 0x16))
        events.clear()
    print("Bluetooth: busy command retry and pairing/reconnect watchdogs OK")

    # A controller can reject a command after the host stack accepted it,
    # or report a failed connection after a successful command status.
    for rejected in (True, False):
        if rejected:
            call(click)
        inquiry(ds5, b"DualSense", 0x2508)
        event(hci, 0xdd, b"\0")
        assert ("hci_send_cmd", sym["hci_create_connection"]) in events
        events.clear()
        event(hci, 0x0f, bytes([0x0c if rejected else 0, 1, 5, 4]))
        if not rejected:
            event(hci, 0x03, b"\x04\0\0" + ds5 + b"\x01\0")
        now += 4_999_999
        call(poll)
        assert not events, events
        now += 1
        call(poll)
        call(poll)
        assert events == [("gap_inquiry_start", 30)], events
    print("Bluetooth: asynchronous pairing failures restart discovery OK")

    # A paired DS4 interrupts a pending DualSense retry, then fails to connect.
    # Drop the old retry but keep discovery available for the DualSense.
    inquiry(ds5, b"DualSense", 0x2508)
    hci_status = 0x0c
    event(hci, 0xdd, b"\0")
    hci_status = 0
    event(hci, 0x04, ds4 + request)
    events.clear()
    now += 10_000
    call(poll)
    assert not events, events
    event(hci, 0x03, b"\x04\0\0" + ds4 + b"\x01\0")
    now += 5_000_000
    call(poll)
    call(poll)
    assert events == [("gap_inquiry_start", 30)], events
    print("Bluetooth: failed reconnect after interrupted pairing resumes discovery OK")

    # Stop at the non-returning ROM call instead of entering the bootloader.
    def bootloader(machine, address, size, data):
        actions.append("bootloader")
        machine.reg_write(UC_ARM_REG_PC, STOP | 1)

    rom = sym["rom_reset_usb_boot"] & ~1
    cpu.hook_add(UC_HOOK_CODE, bootloader, begin=rom, end=rom)
    actions.clear()
    for _ in range(3):
        button(True, 60)
        button(False, 60)
    button(False, 400)
    assert not actions
    button(False, 100)
    assert actions == ["bootloader"]
    print("BOOTSEL: triple tap enters the bootloader after the click window")



assert call("_Z9load_ratev") == 1
check_descriptors(DS4)
check_descriptors(DS4, jack=True)
check_descriptors(DS5, edge=True)
check_descriptors(DS5)
check_volume()
for index in range(3):
    for pad in (DS4, DS5):
        check_display(pad, index)
for pad in (DS4, DS5):
    check_settings(pad)
check_handoff()
