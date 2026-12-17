"""Run two silent Windows game processes through a local, rate-limited TCP relay."""
import argparse
import ctypes
import os
from pathlib import Path
import queue
import random
import re
import shutil
import socket
import subprocess
import threading
import time

parser = argparse.ArgumentParser()
parser.add_argument("game", type=Path, help="Disposable Bloodshot folder")
parser.add_argument("out", type=Path)
parser.add_argument("--scenario", default="turning")
parser.add_argument("--delay", type=int, default=40, help="One-way delay in ms")
parser.add_argument("--mbps", type=float, default=5)
parser.add_argument("--jitter", type=int, default=0, help="Random additional delay, up to this many ms")
parser.add_argument("--stall", type=int, default=0, help="Block each direction once at 4s for this many ms")
parser.add_argument("--baseline", action="store_true", help="Allow the unpatched game to fall behind")
parser.add_argument("--port", type=int, default=27860)
args = parser.parse_args()
data = args.game.resolve() / "data"
out = args.out.resolve()
out.mkdir(parents=True, exist_ok=True)
ctypes.windll.kernel32.SetErrorMode(0x8003)
stats = {"host": [], "guest": []}


def relay(a, b, role):
    pending = queue.Queue()
    def reader():
        available = 0
        start = None
        stalled = False
        rng = random.Random(role)
        try:
            while True:
                block = a.recv(65536)
                if not block:
                    break
                now = time.perf_counter()
                if start is None:
                    start = now
                if not stalled and now-start >= 4:
                    available = max(available, now) + args.stall*.001
                    stalled = True
                available = max(available, now) + len(block)*8/(args.mbps*1e6)
                stats[role].append((now, len(block), available-now))
                pending.put((available + (args.delay + rng.uniform(0, args.jitter))*.001, block))
        except OSError:
            pass
        finally:
            pending.put((0, None))
    threading.Thread(target=reader, daemon=True).start()
    try:
        while True:
            deadline, block = pending.get()
            if block is None:
                break
            wait = deadline - time.perf_counter()
            if wait > 0:
                time.sleep(wait)
            b.sendall(block)
    except OSError:
        pass
    finally:
        try:
            b.shutdown(socket.SHUT_WR)
        except OSError:
            pass


def serve():
    with proxy.accept()[0] as guest, socket.create_connection(("127.0.0.1", args.port)) as host:
        for s in (guest, host):
            s.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
        threading.Thread(target=relay, args=(guest, host, "guest"), daemon=True).start()
        relay(host, guest, "host")


def launch(role):
    folder = out / role / "data" / "runtime"
    shutil.copytree(data / "runtime", folder, dirs_exist_ok=True)
    env = dict(os.environ, SDL_AUDIODRIVER="dummy", SDL_VIDEODRIVER="dummy", SDL_RENDER_DRIVER="software",
               BLOODSHOT_TEST_NET=role, BLOODSHOT_TEST_NET_PORT=str(args.port + (role == "guest")),
               BLOODSHOT_TEST_NET_SCENARIO=args.scenario, BLOODSHOT_TEST_NET_LOG=str(out/(role+".txt")),
               BLOODSHOT_FRAME_PROFILE=str(out/(role+".csv")), BLOODSHOT_CPU_SHIFT="4",
               BLOODSHOT_WEAPON_ATLAS=str(data/"weapons/atlas.rgba"), BLOODSHOT_DIRECTION_PACK=str(data/"directions"),
               BLOODSHOT_AUDIO_PACK=str(data/"audio"), BLOODSHOT_MOUSE_SENSITIVITY="4")
    for key in "MODERN_CONTROLS CROSSHAIR FREELOOK HD WIDESCREEN WIDE_CAMERA BLUE_GAUGE LIGHTING".split():
        env["BLOODSHOT_"+key] = "1"
    if args.scenario == "view":
        env["BLOODSHOT_TEST_VIEW_EXACT"] = "1"
    (out/(role+".txt")).write_text("")
    with (out/(role+".log")).open("wb") as log:
        proc = subprocess.Popen([str(folder/"bloodshot-core.exe"), "-t", "-d", str(data/"game.bin")],
                                cwd=folder, env=env, stdin=subprocess.PIPE, stdout=log,
                                stderr=subprocess.STDOUT, creationflags=subprocess.CREATE_NO_WINDOW)
    processes.append(proc)
    proc.stdin.write(b"frames 360\nbskey 13 1\nframes 2\nbskey 13 0\nframes 6000\nquit\n")
    proc.stdin.flush()


processes = []
try:
    with socket.socket() as proxy:
        proxy.bind(("127.0.0.1", args.port+1))
        proxy.listen(1)
        threading.Thread(target=serve, daemon=True).start()
        launch("host")
        time.sleep(2)
        launch("guest")
        for p in processes:
            p.wait(timeout=65)
    for role, samples in stats.items():
        assert samples, role
        start = samples[0][0]
        active = [r for r in samples if 2 <= r[0]-start < 8]
        assert active, role
        print("%s %.3f Mbps, peak simulated queue %.1f ms" %
              (role, sum(r[1] for r in active)*8/6e6, max(r[2] for r in samples)*1000))
    assert all(p.returncode == 0 for p in processes)
    final = {}
    for role in stats:
        log = (out/(role+".log")).read_text(errors="replace")
        timing = sorted(float(x) for x in (out/(role+".csv")).read_text().splitlines()[-500:])
        print("%s frame time p99 %.1f ms, worst %.1f ms" % (role, timing[int(.99*len(timing))], timing[-1]))
        assert len(timing) >= 300 and timing[-1] < 250, "render loop stalled"
        rows = [list(map(int, row.split())) for row in (out/(role+".txt")).read_text().splitlines()]
        game = [r for r in rows if r[1:4] == [2,1,1]]
        assert len(game) >= 5, (role, rows)
        if args.scenario == "turning":
            assert len({tuple(r[6:8]) for r in game}) > 2 and len({r[8] for r in game}) > 2
            final[role] = game[-1][1:]
            if role == "host":
                assert any(int(x) > 0 for x in re.findall(r"Coop shots=(\d+)", log))
        if args.scenario == "view":
            assert "world=0 ammo=0 map=0 projection_restored=1" in log and "Own camera responds:" in log
        if args.scenario == "levels":
            assert any(r[1]==3 for r in rows) and game[-1][11] != game[0][11]
        if args.scenario == "hud":
            assert game[-1][9:11]==[96,64]
        if args.scenario == "chat":
            assert "PASS chat twelve ordered messages" in log
        if role == "guest":
            audio = re.search(r"audio received=(\d+) played=(\d+) underruns=(\d+)", log)
            assert audio and int(audio[2]) > 96000, log[-500:]
            print(audio[0])
    if args.scenario == "turning" and not args.baseline:
        assert final["guest"] == final["host"], "guest did not catch up after movement stopped"
        assert stats["host"][-1][2] < .15, "persistent host backlog"
    print("PASS", args.scenario, args.delay*2, "ms RTT,", args.mbps, "Mbps")
finally:
    for p in processes:
        if p.poll() is None:
            p.terminate()
            p.wait()
