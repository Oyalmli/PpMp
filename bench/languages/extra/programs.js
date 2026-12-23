const fib = (n) => n < 2 ? n : fib(n - 1) + fib(n - 2);

function long() {
  let x = 0n, y = 1n;
  for (let i = 0; i < 100000; i++) [x, y] = [y, x + y];
  return Math.ceil(x.toString(16).length / 2);
}

console.log(process.argv[2] === 'fib' ? fib(40) : long());
