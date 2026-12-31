JSON calls check the field of each `$Json.base64`, `$Json.hex` and `$Json.discriminator` annotation, as Cap'n Proto 1.6.1 does.
A base64 or hex field of a type other than `Data` fails the call.
A slot field with a discriminator fails with "only unions can have discriminator".
The checks run in annotation order, so the first failing annotation of a field gives the error.
