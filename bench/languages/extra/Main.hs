import Data.List (foldl')
import GHC.Num.Integer (integerLog2)
import System.Environment (getArgs)

fib :: Int -> Int
fib n = if n < 2 then n else fib (n - 1) + fib (n - 2)

long :: Integer
long = fst (foldl' next (0, 1) [1 .. 100000 :: Int])
  where next (x, y) _ = let z = x + y in z `seq` (y, z)

main :: IO ()
main = do
  [name] <- getArgs
  case name of
    "fib" -> print (fib 40)
    _ -> print (integerLog2 long `div` 8 + 1)
