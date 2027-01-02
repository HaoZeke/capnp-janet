Schema load rejects a Type kind past anyPointer and an AnyPointer kind past implicitMethodParameter.
The check reads field and const types, List element types, and every type a brand of the node binds.
Cap'n Proto 1.6.1 fails these loads with "Supposedly-unreachable branch executed.", and they used to load.
