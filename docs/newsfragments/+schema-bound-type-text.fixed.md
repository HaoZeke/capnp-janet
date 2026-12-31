When a schema binds a generic parameter to a type that is not a pointer type, the load error now names that type, as Cap'n Proto 1.6.1 does.
For example, the error ends with "type = (int32 = void)".
An enum type whose own brand has scopes is still printed without the type.
