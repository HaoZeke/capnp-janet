`(native path)` with 1 argument returns the module table with every binding.
The loader no longer runs a garbage collection that freed that table while Janet was still filling it, which hung, aborted, or corrupted the heap.
