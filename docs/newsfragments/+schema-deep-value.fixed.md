Some schema requests with deep values now load.
A default value, a const value or an annotation value may nest past the reader limit of 64.
1.6.1 SchemaLoader loads such a request.
The load walk now follows a value to the same depth as a type or a brand.
A value nested 21 levels inside an annotation used to fail the whole request.
