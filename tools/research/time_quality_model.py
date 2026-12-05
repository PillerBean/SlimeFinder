#!/usr/bin/env python3
"""3.15.2 research: time-budget -> probability of being within x% of a 5%-existence upper reference.

Model
-----
Infinite 10% black/white grid. One candidate farm result is the union of K 256x256
windows; for the analytic baseline we use an effective independent union area A
(K disjoint windows => A = K * 256 * 256). The black-cell score is then

    X ~ Binomial(A, p=0.1),    mu = A p,    sigma = sqrt(A p (1-p))

A *range* contains R effectively independent candidate results. Its movable
"5%-existence" upper reference U_R is defined by

    P(max_{i=1..R} X_i >= U_R) = 0.05

With a normal approximation this gives U_R = mu + sigma * Phi^-1(1 - 0.05/R).
A time budget T evaluates n = gamma * rate * T effectively independent results,
so the probability of reaching within x (relative) of U_R is

    P_x(T) = 1 - Phi((((1-x)U_R) - mu)/sigma)^n

and the time needed for target probability p is

    T = ln(1-p) / (gamma * rate * ln(Phi(z_x))),  z_x = ((1-x)U_R - mu)/sigma.

This script prints the analytic tables and an optional Monte-Carlo validation on a
periodic 10%-black grid (overlapping windows are spatially correlated; the
effective independent candidate count is much smaller than raw positions).

Usage:
  python time_quality_model.py
  python time_quality_model.py --mc
"""

from __future__ import annotations

import argparse
import math
from statistics import NormalDist

P_BLACK = 0.10
WINDOW = 256
NORMAL = NormalDist()
STANDARD = NormalDist()


def z_for_5pct_max(range_results: float) -> float:
    return STANDARD.inv_cdf(1.0 - 0.05 / range_results)


def upper_reference(effective_area: float, range_results: float, p: float = P_BLACK) -> tuple[float, float, float]:
    mu = effective_area * p
    sigma = math.sqrt(effective_area * p * (1.0 - p))
    return mu, sigma, mu + sigma * z_for_5pct_max(range_results)


def prob_within(x: float, budget_s: float, effective_area: float, range_results: float,
                rate: float, gamma: float = 1.0, p: float = P_BLACK) -> float:
    mu, sigma, upper = upper_reference(effective_area, range_results, p)
    z = ((1.0 - x) * upper - mu) / sigma
    n = max(0.0, gamma * rate * budget_s)
    cdf = STANDARD.cdf(z)
    if cdf <= 0.0 or cdf >= 1.0:
        return 1.0 if cdf >= 1.0 else 0.0
    return 1.0 - cdf ** n


def time_for_prob(x: float, target_p: float, effective_area: float, range_results: float,
                  rate: float, gamma: float = 1.0, p: float = P_BLACK) -> float:
    mu, sigma, upper = upper_reference(effective_area, range_results, p)
    z = ((1.0 - x) * upper - mu) / sigma
    cdf = NORMAL.cdf(z)
    if cdf <= 0.0:
        return float("inf")
    if cdf >= 1.0:
        return 0.0
    return math.log(1.0 - target_p) / (gamma * rate * math.log(cdf))


def expected_best(budget_s: float, effective_area: float, rate: float,
                  gamma: float = 1.0, p: float = P_BLACK) -> float:
    """Expected best of n iid candidate results (normal approximation)."""
    mu = effective_area * p
    sigma = math.sqrt(effective_area * p * (1.0 - p))
    n = max(1.0, gamma * rate * budget_s)
    return mu + sigma * STANDARD.inv_cdf(1.0 - 1.0 / (n + 1.0))


def print_analytic(k: int = 4, rate: float = 1000.0) -> None:
    area = k * WINDOW * WINDOW
    mu = area * P_BLACK
    sigma = math.sqrt(area * P_BLACK * (1.0 - P_BLACK))
    print(f"K={k} effective area={area} mean={mu:.1f} sigma={sigma:.1f} "
          f"max(all-black)={area}")
    print("\n5%-existence range reference (iid normal approximation)")
    print("R_results | z_R | U_R | (U-mu)/mu | U/(K*256^2)")
    for r in (10 ** 4, 10 ** 6, 10 ** 9, 10 ** 12, 5.6e13):
        z = z_for_5pct_max(r)
        u = mu + sigma * z
        print(f"{r:9.0e} | {z:6.3f} | {u:9.1f} | {(u-mu)/mu*100:6.3f}% | {u/area*100:6.3f}%")

    print(f"\nP(within x% of U_R) with R=1e6, rate={rate:g}/s")
    for x in (0.002, 0.005, 0.010, 0.015, 0.020):
        vals = [prob_within(x, t, area, 10 ** 6, rate) for t in (1, 10, 60, 600, 3600)]
        print(f"x={x*100:4.1f}% | " + " ".join(f"T={t:5g}s:{p*100:6.2f}%" for t, p in zip((1, 10, 60, 600, 3600), vals)))

    print(f"\nTime for target probability, R=1e6, rate={rate:g}/s")
    for x in (0.002, 0.005, 0.010, 0.015, 0.020):
        vals = [time_for_prob(x, p, area, 10 ** 6, rate) for p in (0.5, 0.9, 0.95)]
        print(f"x={x*100:4.1f}% | " + " ".join(f"P={p*100:4.0f}%:{t/3600:7.3f}h" for p, t in zip((0.5, 0.9, 0.95), vals)))

    print(f"\nFull-map range R=5.6e13, rate={rate:g}/s")
    for x in (0.005, 0.010, 0.015, 0.020):
        vals = [time_for_prob(x, p, area, 5.6e13, rate) for p in (0.5, 0.9, 0.95)]
        print(f"x={x*100:4.1f}% | " + " ".join(f"P={p*100:4.0f}%:{t/86400:8.2f}d" for p, t in zip((0.5, 0.9, 0.95), vals)))

    print(f"\nExpected best vs budget, R=1e6 and full map")
    for r in (10 ** 6, 5.6e13):
        u = upper_reference(area, r)[2]
        row = []
        for t in (1, 10, 60, 600, 3600):
            best = expected_best(t, area, rate)
            row.append(f"{t:g}s:{best/u*100:6.3f}%U")
        print(f"R={r:9.0e} | " + " ".join(row))


def monte_carlo(worlds: int = 120, grid: int = 1024, samples: int = 100000,
                seed: int = 20261205) -> None:
    try:
        import numpy as np
    except Exception as exc:
        print(f"numpy unavailable: {exc}")
        return
    rng = np.random.default_rng(seed)
    w = WINDOW
    cum = np.zeros((grid + 1, grid + 1), dtype=np.int32)
    max1: list[int] = []
    max4: list[int] = []
    for _ in range(worlds):
        g = (rng.random((grid, grid)) < P_BLACK).astype(np.int32)
        cum[1:, 1:] = g.cumsum(0).cumsum(1)
        xs = rng.integers(0, grid - 2 * w + 1, size=samples)
        zs = rng.integers(0, grid - 2 * w + 1, size=samples)

        def win(x, z):
            x2 = x + w
            z2 = z + w
            return cum[x2, z2] - cum[x, z2] - cum[x2, z] + cum[x, z]

        s1 = win(xs, zs)
        s4 = s1 + win(xs + w, zs) + win(xs, zs + w) + win(xs + w, zs + w)
        max1.append(int(s1.max()))
        max4.append(int(s4.max()))

    print("\nMonte-Carlo periodic 10% grid (correlated overlapping windows)")
    for name, maxima, area in (("K=1 window", np.array(max1), w * w),
                               ("K=4 fixed disjoint cluster", np.array(max4), 4 * w * w)):
        mu = area * P_BLACK
        sigma = math.sqrt(area * P_BLACK * (1.0 - P_BLACK))
        q95 = float(np.quantile(maxima, 0.95))
        z = (q95 - mu) / sigma
        implied = 0.05 / (1.0 - STANDARD.cdf(z))
        model = mu + sigma * z_for_5pct_max(samples)
        print(f"{name}: world_max mean={maxima.mean():.1f} sd={maxima.std():.1f} "
              f"q95={q95:.1f} iid_model={model:.1f} implied_R_eff={implied:.1f} "
              f"q95/mean={q95/mu*100:.3f}%")


def main() -> None:
    ap = argparse.ArgumentParser()
    ap.add_argument("--mc", action="store_true", help="run periodic-grid Monte Carlo")
    ap.add_argument("--k", type=int, default=4)
    ap.add_argument("--rate", type=float, default=1000.0)
    args = ap.parse_args()
    print_analytic(args.k, args.rate)
    if args.mc:
        monte_carlo()


if __name__ == "__main__":
    main()
