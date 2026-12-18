#!/usr/bin/env python3
"""Local Linux SNES audio regression suite. No downloads or ROM uploads."""
import argparse
import concurrent.futures
import hashlib
import os
from pathlib import Path
import shlex
import subprocess
import sys
import tempfile
import zipfile

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
# SHA-1 is only for finding the exact test revision, never for core detection.
# key: (image, host, expected profile prefix, optional longer scenario)
CASES = {
    "ffv": ("E937B54FFF99838E2E853697E4F559359AA91FD6", "snes_turbo_audio", "EchoPort0", "--battle"),
    "rs1": ("6AB826E716869D4065307186A09925DDE7CD488D", "snes_turbo_audio", "EchoPort0", ""),
    "ffvi": ("1C6A6DD90D3463F4532202199885A2C0E9A485F6", "ff6_audio", "Echo7", "--battle"),
    "rs2": ("0D3423A9D7E315A15FF8A3BE588C65BD110E3D65", "rs2_audio", "EchoPort0", "--battle"),
    "dq5": ("1C47ED62C561D7965FE5DC2A03F4C37FEB4A46B5", "dq5_audio", "Chun", ""),
    "dq6": ("3E699DC7E064D6AC84B1981AA150FDF1672B5456", "dq6_audio", "Counter8", "--opening"),
    "momotaro": ("A9E0B5E6B0479871792F8B44F032B71FDB8F12B4", "momotaro_audio", "InvertedEcho", ""),
    "heracles3": ("9A664C160CC97CF9A95AF0A5780B42A2812BAD76", "heracles3_audio", "DualEcho", ""),
    "darkhalf": ("70F4E9C39EEEFC00DFB35E77C604372B305AAE03", "darkhalf_audio", "ToggleEcho", ""),
    "feda": ("33ABD6C2EB5DBC55028A3C830CB51C5D4B1B9918", "feda_audio", "IKUM0507", "--map"),
    "kmt": ("B1D350FDE1AD200D7C331906C3A6FEF7D97A7A97", "kmt_audio", "SplitEcho", ""),
    "ff4": ("EAC14578B3465FFCE874119005F9B244E8565A79", "stage4_audio", "ByteEcho", ""),
    "rs3": ("ED50AC054F664175A2004D3B7423DAAD3021FB7B", "stage4_audio", "EchoE0", ""),
    "ct": ("A82F0FBA9BB111FFD0A878853A4563917D9B67BB", "stage4_audio", "EchoE0", ""),
    "sd2": ("B78A9A844D165345631CEA1B5246C8FCBCDBC162", "stage4_audio", "EchoPort0", "--river"),
    "dq12": ("1C0C6D78BF2BC29160ADF48B17EBF5A5BC46230E", "stage4_audio", "PacketCounter", ""),
    "dq3": ("B711341E4B1022D7645C5313840874AEBC01B7B7", "stage4_audio", "Counter8", ""),
    "smt": ("8166E1A1FF7812EEA85B3225C1C866C151F516F7", "stage4_audio", "RotatingClear", ""),
    "smt2": ("84BB8A37B2575762D825D820D76175071BEE1CA2", "stage4_audio", "AlternatingClear", ""),
    "bak": ("A24EDC1CDB730792F2D1D2A474121FEC24A64CF9", "snes_rpg_audio", "Countdown", ""),
    "ben": ("05A71B38A66F285564EC8447FF4877DB74387860", "snes_rpg_audio", "MusicLatch", ""),
    "law": ("A4312636BFAC45A21B3E2F4475E5DB622E9FC0E3", "snes_rpg_audio", "FrameEcho", ""),
    "ogre": ("F1BB96D66558EE754F9224FEA3C6DE5D91FBA869", "snes_rpg_audio", "ReplyStrobe", ""),
    "eln": ("75EF2ADA1E7DF8E9C3AE7F61B032BF54FF8E798A", "snes_rpg_audio", "ResidentEcho", ""),
    "est": ("FB532E487094037ABA6CFFA0F3D922383E73CB5F", "snes_rpg_audio", "TwinStrobe", ""),
    "oni": ("CF08381A912A03AA3FF800625CE92FF2756F7AC2", "snes_rpg_audio", "Countdown", ""),
    "len": ("F06D078E1B7289F990FE9701EB34092577A38CFD", "snes_rpg_audio", "InverseWord", ""),
    "len2": ("3CDEC34BF2652B278ED482D3F425EFFF2AA64E7E", "snes_rpg_audio", "StreamReply", ""),
    "live": ("F626B0B767D11C62C5CB3F8D1D0171FE5DEB4245", "snes_rpg_audio", "Echo7", ""),
    "metal": ("FDD81B8D91E4A46935189F31E5BC7DDCE868F7BA", "snes_rpg_audio", "DualEcho", ""),
    "ark": ("BA80E259616529F907425BCC553A1A0959F0D7F4", "snes_rpg_audio", "StreamReply", ""),
    "majo": ("673DEE705A490120130F71EF6F878DB5205CB1CC", "snes_adv_audio", "StoryEcho", ""),
    "blue": ("5771B2366802F7FF2F5A2402D11BEB1DA5627DD5", "snes_adv_audio", "BlockPhase", ""),
    "kou": ("B8DEDAE2BFC02F7A5CE79FE67ACDCB2484106743", "snes_adv_audio", "FourLatch", ""),
    "zen": ("CC33B67DA829CE809D3657A353802FF4E6B5BBC2", "snes_adv_audio", "FourLatch", ""),
    "oto": ("2C27B89A244ABE941B6A9FCEB1A674DBEFD1F734", "snes_adv_audio", "RingPort", ""),
    "pino": ("7830EB36452BB193E1C00188DB8DACB17CB742FA", "snes_adv_audio", "StreamReply", ""),
    "yada": ("F13365792C97C423C8689A143B62F85D5F6AD3D1", "snes_adv_audio", "PageLoader", ""),
    "yako": ("000E0846E4B5514138D435EBBE50B23294FDD921", "snes_adv_audio", "PageLoader", ""),
}


def digest(data):
    return hashlib.sha1(data).hexdigest().upper()


def find_images(directory, tmp):
    found = {}
    for path in directory.rglob("*"):
        if path.suffix.lower() not in (".sfc", ".smc") or not path.is_file():
            continue
        if path.stat().st_size > 16 * 1024 * 1024 + 512:
            continue
        data = path.read_bytes()
        header = 512 if len(data) % 32768 == 512 else 0
        sha = digest(data[header:])
        if sha in found or sha not in {case[0] for case in CASES.values()}:
            continue
        if header:
            path = tmp / (sha + ".sfc")
            path.write_bytes(data[header:])
        found[sha] = path.resolve()
    return found


def stale_cache(tmp, sha):
    # Structurally valid old Echo profile, with no game data.
    profile = f"MesenSnesTurboAudio1\n{sha}\nEchoPort0 WordPorts23 ReleaseZero\n".encode()
    coverage = f"Coverage1 {digest(profile)} 0\n".encode()
    manifest = f"MesenTurboAudioZip1\n{sha}\n{digest(profile)}\n{digest(coverage)}\n"
    path = tmp / (sha + ".zip")
    with zipfile.ZipFile(path, "w") as archive:
        archive.writestr("manifest.txt", manifest)
        archive.writestr("profile.txt", profile)
        archive.writestr("coverage.txt", coverage)
    return path


def build(tmp, name, core=None):
    exe = tmp / name
    cmd = shlex.split(os.environ.get("CXX", "g++")) + [
        "-std=c++17", "-O2", "-DLIBRETRO", "-I.", "-ICore", "-IUtilities", "-ILibretro",
        str(HERE / (name + ".cpp")), "-o", str(exe),
    ]
    if core:
        cmd.extend([str(core), "-Wl,-rpath," + str(core.parent)])
    subprocess.run(cmd, cwd=ROOT, check=True)
    return exe


def run_case(tmp, images, key, extended):
    recovery = key == "recovery"
    sha, host, protocol, extra = CASES["kmt" if recovery else key]
    folder = tmp / ("save-" + key)
    cmd = [tmp / ("snes_recovery" if recovery else host)]
    if key in ("ffv", "rs1"):
        cmd.append("--" + key)
    elif host in ("stage4_audio", "snes_rpg_audio", "snes_adv_audio"):
        cmd.append(key)
    cmd.extend([images[sha], folder])
    if recovery:
        cmd.append(stale_cache(tmp, sha))
    elif extended and extra:
        cmd.append(extra)
    try:
        result = subprocess.run(cmd, cwd=tmp, text=True, stdout=subprocess.PIPE,
                                stderr=subprocess.STDOUT, timeout=1800)
        if result.returncode or "PASS " not in result.stdout:
            raise RuntimeError(f"exit {result.returncode}\n{result.stdout[-1500:]}")
        files = list(folder.rglob(sha + ".zip"))
        if len(files) != 1:
            raise RuntimeError("missing or duplicate profile")
        with zipfile.ZipFile(files[0]) as archive:
            lines = archive.read("profile.txt").decode().splitlines()
            if (len(lines) != 3 or lines[:2] != ["MesenSnesTurboAudio1", sha] or
                    not lines[2].startswith(protocol + " ") or archive.testzip()):
                raise RuntimeError(f"wrong profile, expected {protocol}")
        details = [line for line in result.stdout.splitlines() if "similarity" in line or "PASS " in line]
        return True, "\n".join(details)
    except (RuntimeError, OSError, subprocess.TimeoutExpired, zipfile.BadZipFile, KeyError) as exc:
        return False, str(exc)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("rom_dir", nargs="?", help="local .sfc/.smc directory, searched recursively")
    parser.add_argument("--protocols-only", action="store_true", help="run without ROMs or a built core")
    parser.add_argument("--require-all", action="store_true", help="fail if any of the listed revisions is absent")
    parser.add_argument("--extended", action="store_true", help="also run battle, opening and map scenarios")
    parser.add_argument("--core", type=Path, default=ROOT / "mesen2_turbo_libretro.so")
    parser.add_argument("--jobs", type=int, default=1)
    args = parser.parse_args()
    if args.jobs < 1 or (args.protocols_only and args.require_all):
        parser.error("invalid jobs or conflicting suite options")
    with tempfile.TemporaryDirectory(prefix="mesen-snes-") as d:
        tmp = Path(d).resolve()
        subprocess.run([build(tmp, "snes_protocols")], cwd=tmp, check=True)
        if args.protocols_only:
            return 0
        if not args.rom_dir or not Path(args.rom_dir).is_dir() or not args.core.is_file():
            parser.error("provide a ROM directory and built Linux core, or use --protocols-only")
        images = find_images(Path(args.rom_dir), tmp)
        keys = [key for key, case in CASES.items() if case[0] in images]
        missing = [key for key in CASES if key not in keys]
        for key in missing:
            print("SKIP", key, "(ROM not found)", flush=True)
        hosts = {CASES[key][1] for key in keys}
        if "kmt" in keys:
            hosts.add("snes_recovery")
            keys.append("recovery")
        for host in sorted(hosts):
            build(tmp, host, args.core.resolve())
        failed = []
        with concurrent.futures.ThreadPoolExecutor(max_workers=args.jobs) as pool:
            work = {pool.submit(run_case, tmp, images, key, args.extended): key for key in keys}
            for future in concurrent.futures.as_completed(work):
                key = work[future]
                ok, details = future.result()
                print("PASS" if ok else "FAIL", key, "\n" + details, flush=True)
                if not ok:
                    failed.append(key)
        print(f"titles={len(CASES)-len(missing)}/{len(CASES)} skipped={len(missing)} failed={failed}")
        return int(not keys or bool(failed) or (args.require_all and bool(missing)))


if __name__ == "__main__":
    sys.exit(main())
