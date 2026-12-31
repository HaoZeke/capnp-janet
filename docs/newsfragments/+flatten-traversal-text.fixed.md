When the field types of a flattened struct run past the traversal limit of the request, the JSON codec names that limit.
The error carries `Exceeded message traversal limit` and the field and struct names.
Before, it reported that only struct types can be flattened.
