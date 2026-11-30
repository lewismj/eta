# Beta calibration (torch)

Machine learning recovers each counterparty's sensitivity to the three macro drivers from data.

**Data.** 500 days of synthetic shocks $X$ (oil, USD 10y, EUR/USD) and each counterparty's daily log-hazard move:

$$Y = X B^\top + \varepsilon, \qquad \varepsilon \sim N(0,\, 0.05^2)$$

where $B$ (30 x 3) holds the true betas used by the pricer.

**Model.** A linear layer from 3 inputs to 30 outputs, trained with Adam (learning rate 0.05) for 300 epochs on mean squared error, using `std.torch`. Its weight matrix is the learned $\hat B$.

**The chart.** Each point is one beta: true on the x-axis, learned on the y-axis, coloured by driver. Training starts from random weights and moves every point onto the diagonal. *Max beta error* in the Machine learning panel tracks the worst one.

> **Try this:** when training finishes, tick *Price the book with learned betas*. The causal graph's edges, the elasticities and CVA now come from what torch learned; under a macro shock they differ from the truth only by the small estimation error.
