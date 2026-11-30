# Training loss

Mean squared error per epoch of the beta calibration, on a log scale ($\log_{10}$).

- **Training**: error on the 500 days the model learns from.
- **Validation**: error on 200 held-out days it never sees.

Both fall together and flatten on the **noise floor**, $\log_{10}(0.05^2) \approx -2.6$: the variance of the noise in the data, the best any model can do. The model has learned everything that can be learned.

The two curves almost coincide: they end within 0.2% of each other. That is the result, not a scale problem: there is no gap between training and validation to show.

A validation curve that turned up while training kept falling would mean over-fitting. A linear model with 3 inputs and 500 observations has nothing to over-fit, so the two curves stay together.
