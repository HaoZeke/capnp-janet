Schema load rejects a field, method, const or annotation type whose id belongs to a node of another kind, as Cap'n Proto 1.6.1 does.
The check reads a type under any number of nested lists.
It still runs when the request has spent nearly all of its traversal limit.
It also rejects a const whose value has another kind than its type.
