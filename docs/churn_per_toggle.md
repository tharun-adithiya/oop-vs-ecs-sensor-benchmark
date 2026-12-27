ns per toggle / ns per consumed element, N=250,000, source results_hardened/churn_low_summary.csv

| Variant | D=1% C=1% (50 toggles) | D=1% C=5% (250 toggles) | D=5% C=1% (250 toggles) | D=5% C=5% (1250 toggles) |
|---|---|---|---|---|
| `ECS_EnTT` | 58.3 / 4.65 | 48.7 / 5.26 | 49.2 / 6.02 | 40.6 / 6.03 |
| `ECS_EnTT_FlagOnly` | 32.0 / 71.33 | 23.0 / 71.31 | 22.8 / 19.03 | 17.6 / 19.20 |
| `ECS_EnTT_OwningGroup` | 73.3 / 0.49 | 72.2 / 0.50 | 73.1 / 0.50 | 68.6 / 0.50 |
| `Manual_SoA_Bitset` | 12.2 / 2.75 | 10.4 / 5.08 | 11.4 / 1.76 | 3.4 / 2.07 |
| `Manual_SoA_HotCold` | 7.4 / 116.00 | 7.1 / 116.06 | 7.3 / 23.22 | 3.0 / 23.18 |
| `Manual_SoA_IndexList` | 15.3 / 0.55 | 11.4 / 0.65 | 13.8 / 0.87 | 6.6 / 0.89 |
| `OOP_Encapsulated` | 8.0 / 73.25 | 7.4 / 73.34 | 8.3 / 14.58 | 6.9 / 14.68 |
| `OOP_Polymorphic` | 14.8 / 114.19 | 12.0 / 114.64 | 12.8 / 26.54 | 11.0 / 26.65 |

Consumed element = alerted channel (M); full-scan variants visit all N.
