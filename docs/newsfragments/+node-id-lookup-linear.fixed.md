Schema load finds structs, enums and request nodes by id through a hash index.
A request with 64000 structs that each name a missing group now loads in 0.31 s.
Cap'n Proto 1.6.1 loads it in 3.23 s.
The load used to scan for each lookup and took 166 s on that request.
3 more large requests now load in under 0.5 s each.
Struct ids and member names built to share 1 hash chain also load in linear time.
Each hash index takes 1 random seed per process.
