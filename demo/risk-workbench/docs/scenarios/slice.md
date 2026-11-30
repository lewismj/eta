# Book CVA across two drivers

Book CVA as a surface over two drivers, a **slice through the selected scenario**: the other driver is held at that scenario's move (the subtitle says where), so the selected scenario sits exactly on the surface.

**Which two drivers.** By default, the two that contribute most to the selected scenario's change in CVA (its attribution); a different scenario can bring different axes. **3D slice across** in the Scenarios panel picks a pair instead. Each axis spans its driver's plausible range, widened to include the scenario's move.

**What is marked.** Only scenarios that lie on this slice: the selected one (highlighted), any other with the same held move, and *Today* when the held move is zero. A scenario off the slice would be drawn somewhere it does not belong, so it is left out.

**How it is priced.** The surface is $13 \times 13$ whole-book prices from the reverse stress test's response tables (each counterparty's CVA as a function of $x = \beta \cdot s$, tabulated once and built in the background), about $0.01\%$ from the full model. The marked points are full-model prices.

**Reading it.** The curvature is the point: the hazard is exponential in the moves, so equal steps cost more the further out you go, and two drivers moving together cost more than the sum of each alone (the *interaction* in the attribution).

> **Try this:** solve a reverse stress test and *Add as a scenario*: the slice turns to the answer's two largest moves, and the solved point sits on the target level of the surface.
