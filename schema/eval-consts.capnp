@0xc7e2a95d3b41f086;

# Several constants with paths into each. Each lookup must find its own
# constant whatever the file declares after it.

struct Inner {
  v @0 :Int32;
  tags @1 :List(Text);
}

struct Pair {
  a @0 :Int32;
  inner @1 :Inner;
  list @2 :List(Inner);
}

const first :Pair = (a = 1, inner = (v = 10, tags = ["x", "y"]),
                     list = [(v = 100), (v = 101, tags = ["p"])]);
const second :Pair = (a = 2, inner = (v = 20, tags = ["z"]),
                      list = [(v = 200)]);
const big :Int64 = 3;
const name :Text = "n";

struct Holder {
  const third :Pair = (a = 3, inner = (v = 30), list = [(v = 300)]);
  const count :UInt8 = 4;

  struct Deep {
    const fourth :Pair = (a = 4, inner = (v = 40, tags = ["d"]));
    const level :Int16 = -5;
  }
}

const last :Pair = (a = 5, inner = (v = 50), list = [(v = 500), (v = 501)]);
const tail :Float64 = 6.5;
