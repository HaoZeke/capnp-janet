`capnp-eval eval` resolves a constant nested in an interface, such as `Iface.Sub.sc`.
It used to stop at the interface and fail to evaluate the expression.
