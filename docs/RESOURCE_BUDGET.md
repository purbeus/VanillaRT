# VibrantPT & BedrockLOD Resource Budget (RTX 3050 Laptop 4 GB)

Mirrored summary of the minimum-spec resource contract enforced across `VibrantPT` and `BedrockLOD` (full breakdown in `../BedrockLOD/docs/RESOURCE_BUDGET.md`).

| Subsystem / Allocation | 4 GB Laptop Tier (`1080p` DLSS-RR Perf `960×540`, `R_native=10ch`, `R_lod=96–128ch`) | 8–12 GB+ Desktop Tier (`4K` DLSS-RR Perf `1920×1080`, `R_native=26ch`, `R_lod=256–512ch`) |
| :--- | :--- | :--- |
| **Bedrock Base + VV G-Buffers + DWM** | `~1,550 MB` (`10ch` native) | `~2,400–3,000 MB` (`26ch` native) |
| **NVIDIA Streamline DLSS-RR** | `~250 MB` (`960×540 -> 1080p`) | `~550 MB` (`1920×1080 -> 4K`) |
| **`VibrantPT` Core** | **`<= 340 MB`** (`64/32/8 MB` chunk pool, `4,096` TLAS cap, `16 MB` BLAS free pool) | `~550–650 MB` (`160/80/16 MB` chunk pool, `8,192` TLAS cap) |
| **`BedrockLOD` Subtotal VRAM** | **`<= 96 MB` (Hard Cap: `128 MB`)** (`64 MB` quad arena, `12 MB` staging, `15.8 MB` RTs, `2.5 MB` shadows) | `~290 MB` (Hard Cap: `384 MB`) |
| **Combined Total VRAM (All Active)** | **`~2,240 MB / 3,500 MB`** (**> 1.2 GB safety margin**) | `~3,800–4,500 MB` |

Use **`4 GB Laptop Simulation Mode`** in `VibrantPT` (`F8 -> Performance`) or `BedrockLOD` (`F9`) to validate the exact `LowVram4GB` tier budgets on higher-VRAM desktop GPUs.
