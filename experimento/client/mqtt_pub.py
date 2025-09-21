#!/usr/bin/env python3
import argparse, time, json, os, random, string
from paho.mqtt import client as mqtt

# ====== LIDO DO AMBIENTE (setado pelo util.sh) ======
BROKER_HOST = os.environ.get("BROKER_HOST", "127.0.0.1")
BROKER_PORT = int(os.environ.get("BROKER_PORT", "1883"))
TOPIC = os.environ.get("TOPIC", "experimento")
# =====================================================

def rand_payload(seq: int, payload_bytes: int) -> bytes:
    head = f"{seq:08d}|".encode()
    pad_len = max(0, payload_bytes - len(head))
    pad = bytes(''.join(random.choices(string.ascii_letters+string.digits, k=pad_len)), 'ascii')
    return head + pad

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--n-msgs", type=int, required=True)
    ap.add_argument("--rate", type=float, required=True)
    ap.add_argument("--payload-bytes", type=int, default=100)
    ap.add_argument("--outdir", type=str, required=True)
    ap.add_argument("--run-id", type=str, required=True)
    args = ap.parse_args()

    os.makedirs(args.outdir, exist_ok=True)

    c = mqtt.Client(client_id=f"pub-{args.run_id}", protocol=mqtt.MQTTv5)
    c.connect(BROKER_HOST, BROKER_PORT, keepalive=30)

    interval = 1.0 / args.rate
    sent = 0
    t0 = time.perf_counter()
    next_deadline = t0

    for i in range(args.n_msgs):
        payload = rand_payload(i, args.payload_bytes)
        c.publish(TOPIC, payload=payload, qos=0)
        sent += 1
        next_deadline += interval
        while True:
            now = time.perf_counter()
            dt = next_deadline - now
            if dt <= 0: break
            time.sleep(min(dt, 0.002))

    t1 = time.perf_counter()
    duration = t1 - t0
    actual_rate = sent / duration if duration > 0 else float('inf')

    try: c.disconnect()
    except Exception: pass

    out = {
        "run_id": args.run_id,
        "topic": TOPIC,
        "host": BROKER_HOST,
        "port": BROKER_PORT,
        "n_msgs": args.n_msgs,
        "payload_bytes": args.payload_bytes,
        "target_rate_msgs_per_s": args.rate,
        "duration_s": duration,
        "actual_rate_msgs_per_s": actual_rate,
        "sent": sent
    }
    out_path = os.path.join(args.outdir, "pub.json")
    with open(out_path, "w") as f:
        json.dump(out, f, indent=2)

    print(f"[pub] sent={sent} in {duration:.3f}s ; rate~{actual_rate:.1f} msg/s ; out={out_path}")

if __name__ == "__main__":
    main()
