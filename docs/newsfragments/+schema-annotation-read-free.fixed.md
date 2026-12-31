Annotation reads during a schema load no longer spend the traversal limit, as in Cap'n Proto 1.6.1.
Before, a struct whose fields shared 1 list of 300 `$Json.name` annotations was left out of the load from 2491 fields, and its type was unknown.
1.6.1 loads such a struct up to 3964 fields, and so does the library now.
