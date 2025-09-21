#!/usr/bin/env bash
set -euo pipefail

echo "==> Atualizando pacotes..."
sudo apt-get update -y

echo "==> Instalando sysstat (pidstat), ifstat e mosquitto..."
sudo apt-get install -y sysstat ifstat mosquitto mosquitto-clients

echo "==> Verificando versões..."
pidstat -V || echo "pidstat não encontrado"
ifstat -v  || echo "ifstat não encontrado"
mosquitto -h | head -n1 || echo "mosquitto não encontrado"

echo "✅ Tudo pronto."
