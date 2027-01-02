Schema load rejects a capability pointer anywhere in a node, as Cap'n Proto 1.6.1 does.
The error is "Message contained invalid capability pointer."
Before, such a pointer loaded in a slot the loader skips, such as a nested node name or an annotation value.
