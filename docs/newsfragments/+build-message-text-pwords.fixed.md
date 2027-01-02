`capnp/build-message` rejects a `:text` pointer index of `pwords` or more with "pointer index exceeds the struct section".
Before, the text pointer went to the word after the pointer section.
That word could hold the root pointer or the bytes of another text field, so the message read back wrong.
