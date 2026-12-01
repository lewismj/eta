## Independence tests

Every test PC ran, newest first. For variables $a, b$ and conditioning set
$S$, the sample partial correlation $\hat r$ gives Fisher's

$$z = \tfrac12 \ln\frac{1+\hat r}{1-\hat r}\,\sqrt{n - |S| - 3},\qquad p = 2\,(1 - \Phi(|z|)).$$

$p > \alpha$ is read as independence and the edge is deleted. The partial
correlation comes from the inverse of the correlation sub-matrix on
$\{a, b\} \cup S$: $\hat r = -P_{ab}/\sqrt{P_{aa} P_{bb}}$.

Note what a test can and cannot see: **failing to reject** independence is
not evidence of independence when $n$ is small.
