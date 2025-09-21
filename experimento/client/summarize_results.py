#!/usr/bin/env python3
import argparse, json, os, glob, statistics as stats

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--outdir", required=True)
    args = ap.parse_args()

    pub_path = os.path.join(args.outdir, "pub.json")
    sub_paths = sorted(glob.glob(os.path.join(args.outdir, "subs_proc_*.json")))
    if not os.path.exists(pub_path):
        raise SystemExit(f"Arquivo não encontrado: {pub_path}")
    if not sub_paths:
        raise SystemExit(f"Nenhum arquivo de subs encontrado em {args.outdir}")

    with open(pub_path) as f:
        pub = json.load(f)

    per_proc_samples = []
    all_counts = []
    per_proc_totals = []

    for p in sub_paths:
        with open(p) as f:
            data = json.load(f)
        per_sub = data["per_sub"]
        ids = sorted(per_sub.keys())
        sample_id = ids[0]
        per_proc_samples.append((data["process_id"], sample_id, per_sub[sample_id]))
        counts = list(per_sub.values())
        all_counts.extend(counts)
        per_proc_totals.append((data["process_id"], sum(counts), data["n_subs"]))

    total_subs = len(all_counts)
    sum_recv = sum(all_counts)
    min_c = min(all_counts)
    max_c = max(all_counts)
    median_c = int(stats.median(all_counts)) if all_counts else 0

    print("\n==== RESUMO DO EXPERIMENTO ====")
    print(f"Broker: {pub['host']}:{pub['port']}  | Tópico: {pub['topic']}")
    print(f"Publisher: sent={pub['sent']} msgs  payload={pub['payload_bytes']} bytes")
    print(f"Alvo taxa={pub['target_rate_msgs_per_s']} msg/s | Real ~{pub['actual_rate_msgs_per_s']:.1f} msg/s | Duração={pub['duration_s']:.3f}s")
    print(f"Assinantes: {total_subs} no total")
    print(f"Distribuição por sub: min={min_c}  mediana={median_c}  max={max_c}  soma_global={sum_recv}")

    print("\nExemplo (1 sub por processo):")
    for pid, sid, val in sorted(per_proc_samples):
        print(f"  [proc {pid:02d}] {sid}: {val} msgs")

    print("\nTotal por processo:")
    for pid, tot, nsubs in sorted(per_proc_totals):
        print(f"  [proc {pid:02d}] subs={nsubs}  total_msgs={tot}")

    ok = (min_c == pub["sent"] and max_c == pub["sent"]) if total_subs else False
    print("\nSTATUS:", "OK ✅" if ok else "PARCIAL ⚠️ (alguns subs não receberam tudo)")

if __name__ == "__main__":
    main()
