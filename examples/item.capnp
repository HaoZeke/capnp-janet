@0x8a1b2c3d4e5f6072;

struct Item {
  count @0 :UInt32 = 3;
  label @1 :Text = "plain";
  blob @2 :Data;

  union {
    quiet @3 :Void;
    note :group {
      title @4 :Text;
    }
  }

  tags @5 :List(Text);
}
