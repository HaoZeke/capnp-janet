Converting a message to text or JSON makes fewer memory allocations.
A struct or list with up to 16 fields or elements whose layout is not yet decided needs none.
Converting 200000 structs and 50000 lists makes 420 allocations instead of 500488 for text, and 1000534 instead of 1500600 for JSON.
CPU time for that conversion drops from 0.115 s to 0.103 s for text and from 0.163 s to 0.157 s for JSON.
The output is the same.
