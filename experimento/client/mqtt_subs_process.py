#!/usr/bin/env python3
import argparse, time, threading, json, os
from collections import defaultdict
from paho.mqtt import client as mqtt

# ====== LIDO DO AMBIENTE (setado pelo util.sh) ======
BROKER_HOST = os.environ.get("BROKER_HOST", "127.0.0.1")
BROKER_PORT = int(os.environ.get("BROKER_PORT", "1883"))
TOPIC = os.environ.get("TOPIC", "experimento")
# =====================================================

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--process-id", type=int, required=True)
    ap.add_argument("--n-subs", type=int, required=True)  # <=100
    ap.add_argument("--duration", type=float, required=True)  # segundos
    ap.add_argument("--outdir", type=str, required=True)
    args = ap.parse_args()

    if args.n_subs < 1 or args.n_subs > 100:
        raise SystemExit("n-subs deve estar em [1,100] por processo")

    os.makedirs(args.outdir, exist_ok=True)

    counters = defaultdict(list)
    clients = []

    def make_on_message(cid):
        def on_message(_c, _u, msg):
            counters[cid].append(1)
        return on_message

    def start_sub(idx):
        cid = f"sub-p{args.process_id:02d}-{idx:03d}"
        c = mqtt.Client(client_id=cid, protocol=mqtt.MQTTv5)
        c.on_message = make_on_message(cid)
        c.connect(BROKER_HOST, BROKER_PORT, keepalive=60)
        c.subscribe(TOPIC, qos=0)
        c.loop_start()
        return c, cid

    ids = []
    for i in range(1, args.n_subs + 1):
        c, cid = start_sub(i)
        clients.append(c)
        ids.append(cid)

    print(f"[subs p{args.process_id:02d}] inicializado todas as conexões nos subs")
    time.sleep(args.duration)

    for c in clients:
        try:
            c.disconnect()
        except Exception:
            pass
        c.loop_stop()

    print(f"[subs p{args.process_id:02d}] conexões fechadas, salvando resultados...")
    per_sub = {cid: len(counters[cid]) for cid in ids}
    total = sum(per_sub.values())

    out = {
        "process_id": args.process_id,
        "n_subs": args.n_subs,
        "topic": TOPIC,
        "host": BROKER_HOST,
        "port": BROKER_PORT,
        "duration": args.duration,
        "received_total": total,
        "per_sub": per_sub,
    }
    out_path = os.path.join(args.outdir, f"subs_proc_{args.process_id:02d}.json")
    with open(out_path, "w") as f:
        json.dump(out, f, indent=2)

    print(f"[subs p{args.process_id:02d}] total={total} ; exemplo {ids[0]}={per_sub[ids[0]]} ; out={out_path}")

if __name__ == "__main__":
    main()
