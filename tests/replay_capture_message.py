# SPDX-License-Identifier: GPL-2.0-only
"""What the screen says while LIVE ND, STAR TRAILS and HDR are taken and merged, both slots, from stock's own picture
routine. Stock's drawing calls are stand-ins that note what they are asked for. Run as replay_shoot_gate.py."""
import arm_guest
from replay_shoot_gate import Cam, IN
from replay_capture_gate import F, TAKING, ARMED, MERGING, ND, PAIR, TRAILS
WHY = {1: "USE UNCOMPRESSED RAW", 2: "PHOTOS DO NOT MATCH", 3: "PHOTO NOT FOUND", 4: "CARD ERROR", 5: "CARD BUSY", 6: "NOT ENOUGH MEMORY", 7: "HDR: NO PAIR",
       9: "RESTART THE CAMERA", 10: "HDR: LIGHT CHANGED", 32: "LIVE ND STOPPED", 33: "LIVE ND NEEDS ES", 34: "TURN RAW ON", 35: "AE BKT: 3 FRAMES", 36: "PHOTOS NOT MERGED", 37: "AE BKT: CONTINUOUS",
       38: "3 FRAMES, CONTINUOUS"}
for slot in "ab":
    c = Cam(slot, False); e = c.e; log = []; box = []
    for a, n in ((0x03BF4464, "box"), (0x03BF3DD4, "font"), (0x03FCA5F4, "colour"), (0x03BF3008, "text")):
        e.stub(a)
        e.hook(lambda *_, n=n: log.append(e.r(e.reg("r3"), 64).split(b"\0")[0].decode() if n == "text" else None), a, a)
    # Rows of 24 and columns of 20 on 640 x 480. Clear of stock's touch buttons, from x 600, of the scale on the left and of the date, to y 78.
    e.hook(lambda *_: box.append([e.reg("r%d" % i) for i in range(4)]), 0x03BF4464, 0x03BF4464)
    for a in (0x12CB064, 0x1296C04, 0x1296E74, 0x12B6834, 0x2123E70): e.stub(a)
    e.stub(0x03BFE118, 1); e.w(0x01CBFC98, b"\3"); e.w32(0x0005C104, 7000)
    cap, ser = c.sym["g_pro_cap"], c.sym["g_pro_ser_trace"]; e.w(cap, bytes(136)); e.w(ser, bytes(48))
    put = lambda n, v: e.w32(cap + F[n], v)
    tick = lambda n: e.w32(0x0005C104, e.r32(0x0005C104) + n)
    def draw():
        log.clear(); e.w(0x03AB7CB1, b"\1"); e.reg("sp", arm_guest.STACK); e.start(0x03BFEEDC, 0x03BFEEEC)
        said = [t for t in log if t]; assert len(said) <= 1 and all(len(t) <= 20 for t in said), said
        return said[0] if said else ""
    assert draw() == ""
    for mode, name, count in ((ND, "LIVE ND", 16), (TRAILS, "STAR TRAILS", 16), (PAIR, "HDR", 2)):
        put("mode", mode); put("count", count); put("state", TAKING); put("shown", 1)
        total = 3 if mode == PAIR else count + 1
        assert draw() == f"{name} 1/{total}"; put("shown", total); put("state", ARMED); assert draw() == f"{name} {total}/{total}"
        put("state", MERGING); e.w32(ser, 0); e.w32(0x0005C104, 8000); assert draw() == "MERGING 0 %"
        tick(200); assert draw() == "HALF PRESS TO STOP"
        put("state", 0); put("ended", e.r32(cap + F["ended"]) + 1); put("why", 0); assert draw() == f"{name} MERGED"
        e.w(0x01CBFC98, b"\5"); assert draw() == ""; e.w(0x01CBFC98, b"\3")
        tick(500); assert draw() == "" and draw() == ""
    put("mode", ND)
    for why, text in WHY.items():
        put("why", why); put("ended", e.r32(cap + F["ended"]) + 1); got = draw(); assert got == text, (why, got); tick(500); assert draw() == ""
    # While a series mode is on and nothing else is to be said, its name stays in the shooting view.
    e.w32(cap + F["state"], 0)
    for mode, opt, drive, es, text in ((ND, 3, 0, 1, "LIVE ND 8"), (TRAILS, 4, 0, 1, "STAR TRAILS 16"), (TRAILS, 1, 0, 1, "STAR TRAILS 4"), (PAIR, 1, 5, 0, "HDR MERGE"),
                                       (ND, 3, 0, 0, "LIVE ND NEEDS ES"), (ND, 3, 1, 1, "LIVE ND NOT READY"), (TRAILS, 4, 5, 1, "TRAILS NOT READY"), (TRAILS, 4, 0, 0, "STAR TRAILS NEEDS ES"), (PAIR, 1, 0, 1, "HDR MERGE NOT READY")):
        assert e.call(c.sym["pro_ser_select"], mode, opt) == 1; e.w(IN + 4, bytes([drive])); e.w(IN + 0x8A, bytes([es]))
        box.clear(); assert draw() == draw() == text, (text, draw())
        assert box and all(3 <= b[0] and b[1:] == [5, 33 - b[0], 6] and b[2] <= 30 for b in box), (text, box)
        e.w(0x01CBFC98, b"\5"); assert draw() == ""; e.w(0x01CBFC98, b"\3")        # not in Playback, nor on the movie side
        e.w32(0x01CBF518, 0x04000000); assert draw() == ""; e.w32(0x01CBF518, 0)
        keep = e.r(0x01CC6424, 2); e.w(0x01CC6424, b"\x08\2"); assert draw() == ""; e.w(0x01CC6424, keep)      # while a clip is recorded
        assert e.call(c.sym["pro_ser_select"], mode, 0) == 1; assert draw() == ""
print("PASS capture messages, both slots")
