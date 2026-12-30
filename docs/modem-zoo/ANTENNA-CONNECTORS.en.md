# Modem antenna connectors

[← Modem Zoo](README.en.md) · [Русский](ANTENNA-CONNECTORS.md) · **English**

Alpha 2 reference for displaying RX bars in connector order. The owner compiled these notes from manufacturers’ documents and teardowns on 27 December 2026. **We have not independently reviewed those documents or checked connector order on hardware.** Before adding an order to a profile, verify it against a drawing, a board photo or individual antenna tests.

For M.2, face the label towards you with the edge contacts down. Read from left to right.

## Reported connector order

| Modem | Left to right | Notes |
|---|---|---|
| Foxconn T99W175 (DW5930e), 4 connectors | D/G (ANT3), M2 (ANT2), M1 (ANT1), M (ANT0) | 2×2 uses the outer pair |
| Foxconn T77W968 (DW5821e), 4 connectors | D/G (AUX), M2, M1, M (MAIN) | 2×2 uses the outer pair |
| Fibocom FM350-GL, 4 connectors | D/G (ANT3), M2 (ANT2), M1 (ANT1), M (ANT0) | Check the label. Drawings differ between revisions. |
| Fibocom L850-GL, 2 connectors | D/G (AUX), M (MAIN) | |
| Quectel RM520N-GL, RM500Q-GL, 4 connectors | ANT0, ANT1, ANT2, ANT3 | Reverse of the laptop layout. The two test pads near ANT3 are not connectors. |
| Sierra EM7455, EM7565, 3 connectors | Main, GNSS, Aux | |

## Known labels, order to be verified

| Modem | Labels |
|---|---|
| Quectel EM160R-GL, 4 connectors | M, M1, M2, D/G. Owners report D/G on the left. |
| Quectel EM12-G, 3 connectors | M, D, G (GNSS) |
| Fibocom L860-GL, 4 connectors | M, M1, M2, D/G |
| HP lt4220 / LN940 (T77W676), HP lt4120 (T77W595), 2 connectors | Main (5), Aux (6) |
| Telit FN990, 5 connectors | ANT0–ANT3 and GNSS |
| Compal RXM-G1 | 4 Sub-6 and 3 mmWave connectors |
| Quectel EP06 | Layout unknown. The M.2 orientation rule does not apply to this mini PCIe board. Two receive chains (profile `quectel-ep06`). |

## Two-antenna variants

- **FM350 GL-16** has a two-antenna variant (working notes).
- **T77W968** also comes with two antennas ([Telegram field notes](TELEGRAM-FIELD-NOTES.en.md)).
- USB IDs do not distinguish these boards. A chain without an antenna may report a noise floor, which alone does not establish a loose cable.

## Mapping RX chains to connectors

The mapping varies by band. On common LTE bands, RX0 and RX1 use the outer ANT0 and ANT3 connectors on RM520N-GL and FM350-GL. On B8 and B20, ANT1 and ANT2 do not receive. At 3.3–5 GHz, ANT2 becomes the main connector on RM520N-GL. Check the mapping on the band in use before assigning bars to connectors.
