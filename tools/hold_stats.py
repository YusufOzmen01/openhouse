"""Covered-hold stats (#219) from a SteamVR vrserver.txt or an lhtool session replay's output:
python3 -I tools/hold_stats.py <vrserver.txt or lhtool output>

The "flew off: <reason>" lines count filter resets; the kind column (covered, flew off) counts holds."""
import re
import statistics
import sys
from collections import defaultdict

# vrserver.txt lines have "[INFO] SERIAL: ...", lhtool's {"event":"SERIAL: ..."}: both start at "] " or '"'
DEV = r'(?:\] |")([^\s"]+): '
# "body role left foot unused: LHR-A has it": the serial has no role (group 2 None)
ROLE = re.compile(DEV + r"body role (?:\w+(?: \w+)? unused:|(\w+(?: \w+)?))")
# moving-with is logged just before its hold's "holding the pose" line; a hold's end clears it
MOVING = re.compile(DEV + r"covered: moving with")
END = re.compile(
    DEV + r"(?P<kind>covered|flew off): hold ended \((?P<why>[^,)]+)(?:, correction (?P<cm>[\d.]+) cm"
    r"(?: \((?P<up>-?[\d.]+) cm up\))? (?P<deg>[\d.]+) deg(?:, plain hold (?P<plain>[\d.]+) cm)?)?\)"
    r" after (?P<s>[\d.]+) s.*?bias moved (?P<bias>[\d.]+) deg/s, rested (?P<rested>[\d.]+) s")
FLEW = {"out of bounds": "position out of bounds", "none fits the pose": "none fits the pose",
        "rotating": "rotating at", "contradicting the pose": "keeps contradicting the pose"}

END_TAIL = ("covered: hold ended (light back, correction 12.3 cm (-4.1 cm up) 2.1 deg, plain hold 9.8 cm) after 9.2 s, "
            "turned 79.4 deg, bias moved 0.01 deg/s, rested 0.5 s")
for sample in ("Wed Dec 09 2026 13:29:48.955 [Info] - lighthouse: [INFO] LHR-6C134203: " + END_TAIL,
               '{"event":"LHR-6C134203: ' + END_TAIL + '","level":"info","serial":"LHR-6C134203","t":12.5}'):
    m = END.search(sample)
    assert m and (m[1], m["why"], m["cm"], m["up"], m["deg"], m["plain"], m["s"], m["rested"]) == \
        ("LHR-6C134203", "light back", "12.3", "-4.1", "2.1", "9.8", "9.2", "0.5"), (sample, m and m.groupdict())
m = END.search('{"event":"LHR-1: flew off: hold ended (light back, correction 3.1 cm 4.2 deg) after 0.3 s, turned 40.0 deg, '
               'bias moved 0.00 deg/s, rested 0.0 s (restarts","t":3}')
assert m and (m["kind"], m["why"], m["cm"], m["deg"], m["s"]) == ("flew off", "light back", "3.1", "4.2", "0.3"), m
m = END.search("[INFO] LHR-1: covered: hold ended (IMU gap) after 3.0 s, turned 1.0 deg, bias moved 0.00 deg/s, rested 0.0 s (restarts")
assert m and (m["kind"], m["why"], m["cm"]) == ("covered", "IMU gap", None), m
assert ROLE.search('{"event":"LHR-1: body role left foot (--role)","level":"info"}').groups() == ("LHR-1", "left foot")
assert ROLE.search("[INFO] LHR-1: body role waist").groups() == ("LHR-1", "waist")
assert ROLE.search("[INFO] LHR-B: body role left foot unused: LHR-A has it").groups() == ("LHR-B", None)
assert MOVING.search('{"event":"LHR-1: covered: moving with the leg around LHR-2","t":3}')[1] == "LHR-1"
assert MOVING.search("[INFO] LHR-1: covered: moving with the body around the neck")[1] == "LHR-1"
assert ROLE.search("[INFO] LHR-3: body role left hand (controller)").groups() == ("LHR-3", "left hand")


def length(s):
    return "<10 s" if s < 10 else "10-60 s" if s < 60 else "60-300 s"


def main(path):
    roles, moved, groups = {}, set(), defaultdict(list)
    counts = defaultdict(int)
    with open(path, encoding="utf-8", errors="replace") as f:
        for line in f:
            if r := ROLE.search(line):
                roles[r[1]] = r[2] or "none"
            elif r := MOVING.search(line):
                moved.add(r[1])
            elif r := END.search(line):
                counts["holds"] += 1
                counts["ended: " + r["kind"] + ", " + r["why"]] += 1
                key = (r["kind"], roles.get(r[1], "no role"), "moved" if r[1] in moved else "plain", length(float(r["s"])))
                groups[key].append(r)
                moved.discard(r[1])
            elif re.search(r"Doorman Dongle \S+ closed", line):
                counts["dongle closed"] += 1
            else:
                for name, text in FLEW.items():
                    counts["flew off: " + name] += text in line

    def med_max(rows, field):
        v = [abs(float(r[field])) for r in rows if r[field] is not None]  # up: its size, either way
        d = 2 if field == "bias" else 1
        return f"{statistics.median(v):.{d}f} / {max(v):.{d}f}" if v else "-"

    cols = ["kind", "role", "moved", "length", "n", "light back", "corr cm", "deg", "plain cm", "up cm", "rested s", "bias deg/s"]
    print("| " + " | ".join(cols) + " |\n|" + "---|" * len(cols))
    for key in sorted(groups):
        rows = groups[key]
        print("| " + " | ".join([*key, str(len(rows)), str(sum(r["cm"] is not None for r in rows)),
                                 *(med_max(rows, k) for k in ("cm", "deg", "plain", "up", "rested", "bias"))]) + " |")
    print("\ncells are median / max; light back = holds that ended with a correction")
    for k in ("holds", *sorted(k for k in counts if k.startswith("ended: ")), "dongle closed", *("flew off: " + n for n in FLEW)):
        print(f"{k}: {counts[k]}")


if __name__ == "__main__":
    main(sys.argv[1])
