#!/usr/bin/env bash
# Build the SukiSU-Nova KernelSU LKM with the integrated SUSFS extension.
# Default target is Android17-6.18 KMI generation 6; pass another KMI as $1.
set -euo pipefail

KMI="${1:-android17-6.18-kg6}"
ODIR="${ODIR:-$(realpath .)/out/${KMI}-susfs}"

# SUSFS is part of this tree's extension/susfs_extension implementation.
# CONFIG_KSU=m keeps KernelSU out of the base kernel and produces kernelsu.ko.
exec ddk build "$KMI" "ODIR=$ODIR" \
    -e CONFIG_KSU=m \
    -e CONFIG_KPM=y
