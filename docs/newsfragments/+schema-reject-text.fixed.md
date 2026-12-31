A schema node that fails the checks of the C++ SchemaLoader is now reported with the 1.6.1 description when its type is decoded, after "no schema node loaded; ".
This covers a union of 1 member, a union discriminant or field offset out of bounds, a duplicate field, enumerant or method name, and a field code order out of range.
Before, these nodes were left out with no text, so decoding them reported "unknown type".
A struct with more union fields than fields, or whose discriminant count does not match its union fields, was loaded before and is now rejected, as 1.6.1 does.
