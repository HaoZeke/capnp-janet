@0x9a1b2c3d4e5f6071;

struct Inner {
  n @0 :UInt8 = 3;
}

struct Probe {
  age @0 :UInt32 = 25;
  flag @1 :Bool = true;
  score @2 :Int64 = -9;
  name @3 :Text = "anon";
  bytes @4 :Data;
  inner @5 :Inner;
}
