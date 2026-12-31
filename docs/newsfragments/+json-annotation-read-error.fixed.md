A JSON call fails when a JSON annotation it reads from the schema has the wrong pointer kind.
The check covers annotation lists, name and discriminator texts, and flatten and discriminator options.
Cap'n Proto 1.6.1 fails the call with the reader error, and the call used to skip the annotation.
A flatten annotation value now reads as its options struct whatever its union member.
A null enumerant name gives the enumerant an empty name.
Both match 1.6.1.
