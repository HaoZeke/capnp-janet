A root text or data value reads at nesting limit zero. A root struct, or a root list that is not text or data, still fails at that limit and succeeds at one, matching Cap'n Proto C++ 1.4.0.
