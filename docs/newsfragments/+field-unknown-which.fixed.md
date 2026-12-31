A struct field whose union tag is neither slot nor group still loads, as in Cap'n Proto 1.6.1.
Text encoding now fails on that field.
Text decoding fails when it names that field.
Every JSON call on its struct fails too.
The error is "Supposedly-unreachable branch executed.", which 1.6.1 gives when it asks the field for its type.
