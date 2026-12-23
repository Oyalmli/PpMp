module Main (main) where

import Control.Monad (forM_, unless)
import Data.Array (Array)
import Data.Array.ST (newArray, readArray, runSTUArray, writeArray)
import Data.Array.Unboxed (UArray, assocs, elems, listArray, (!))
import Data.List (scanl', sort)
import qualified Data.Map.Strict as Map
import qualified Data.Text as Text
import qualified Data.Text.IO as Text
import System.Environment (getArgs)

randoms :: [Int]
randoms = map (`div` 1000) . drop 1 $ iterate next 42
  where next s = (s * 1103515245 + 12345) `mod` 2147483648

countWords :: IO ()
countWords = do
  text <- Text.getContents
  let counts = Map.fromListWith (+) [(w, 1 :: Int) | w <- Text.words text]
  print (Map.size counts)
  print (maximum counts)

sorted :: Int
sorted = sum $ zipWith (*) (sort (take 3000000 randoms)) (cycle [0 .. 6])

queens :: Int -> Int
queens n = place 0 [] [] []
  where
    place r cols ups downs
      | r == n = 1
      | otherwise = sum
          [ place (r + 1) (c : cols) (r + c : ups) (r - c : downs)
          | c <- [0 .. n - 1], c `notElem` cols, r + c `notElem` ups, r - c `notElem` downs ]

floyd :: Int
floyd = sum . elems $ foldl' through start [0 .. n - 1]
  where
    n = 400
    table = listArray ((0, 0), (n - 1, n - 1)) :: [Int] -> UArray (Int, Int) Int
    start = table [(i * n + j) * 7919 `mod` 1009 + 1 | i <- [0 .. n - 1], j <- [0 .. n - 1]]
    through d k = table [min (d ! (i, j)) (first + d ! (k, j)) | i <- [0 .. n - 1], let first = d ! (i, k), j <- [0 .. n - 1]]

life :: Int
life = length . filter id . elems $ iterate step start !! 400
  where
    n = 16384
    board = listArray (0, n - 1) :: [Bool] -> UArray Int Bool
    start = board [x `mod` 3 == 0 | x <- take n randoms]
    step a = board [alive x (near i) | (i, x) <- assocs a]
      where
        near i = at (i - 129) + at (i - 128) + at (i - 127) + at (i - 1) + at (i + 1) + at (i + 127) + at (i + 128) + at (i + 129)
        at i = fromEnum (a ! (i `mod` n))
    alive x k = k == 3 || k == (2 :: Int) && x

lcs :: Int
lcs = last $ foldl' row (0 <$ (0 : ys)) xs
  where
    (xs, ys) = splitAt 3000 . take 6000 $ map (`mod` 4) randoms
    row above x = scanl' next 0 (zip3 ys above (drop 1 above))
      where next left (y, diagonal, up) = if x == y then diagonal + 1 else max left up

-- | The table fills itself in: each length is worked out when it is needed.
collatz :: Int
collatz = maximum lengths
  where
    limit = 600000
    lengths = listArray (1, limit - 1) (1 : map next [2 .. limit - 1]) :: Array Int Int
    next n = 1 + chain (if even n then n `div` 2 else 3 * n + 1)
    chain n = if n < limit then lengths ! n else next n

sieve :: Int
sieve = sum [i | (i, False) <- assocs composite]
  where
    n = 10000000 - 1
    composite = runSTUArray $ do
      a <- newArray (2, n) False
      forM_ (takeWhile (\i -> i * i <= n) [2 ..]) $ \i -> do
        crossed <- readArray a i
        unless crossed $ forM_ [i * i, i * i + i .. n] $ \j -> writeArray a j True
      pure a

main :: IO ()
main = do
  args <- getArgs
  case args of
    ["words"] -> countWords
    ["sort"] -> print sorted
    ["queens"] -> print (queens 12)
    ["floyd"] -> print floyd
    ["life"] -> print life
    ["lcs"] -> print lcs
    ["collatz"] -> print collatz
    ["sieve"] -> print sieve
    _ -> print (0 :: Int)
