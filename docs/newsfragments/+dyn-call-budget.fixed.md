A loaded schema no longer stops working after many calls.
Each decode, encode, eval or field read starts from the traversal counter left by the load.
A long-running program therefore does not reach the 8 Mi word limit.
