## Deflated Sharpe ratio

Bailey and López de Prado (2014). Under the null, the expected maximum of
$K$ estimated Sharpe ratios with variance $V$ is approximately

$$SR_0 = \sqrt{V}\left((1-\gamma)\, Z^{-1}\!\left(1-\tfrac1K\right) + \gamma\, Z^{-1}\!\left(1-\tfrac{1}{Ke}\right)\right)$$

with $\gamma \approx 0.5772$ the Euler-Mascheroni constant. The deflated
Sharpe ratio is the probability that the true Sharpe ratio exceeds $SR_0$,
allowing for track record length $T$, skewness $\hat\gamma_3$ and kurtosis
$\hat\gamma_4$ (all per period):

$$\mathrm{DSR} = Z\!\left(\frac{(\widehat{SR} - SR_0)\sqrt{T-1}}{\sqrt{1 - \hat\gamma_3\, \widehat{SR} + \frac{\hat\gamma_4 - 1}{4}\, \widehat{SR}^2}}\right).$$

Deflation answers *how many things did you try?* The causal graph answers
the other question: *is the thing you found a cause?* A strategy needs
both: a deflated Sharpe ratio for the search, and a valid adjustment set
for the specification.
