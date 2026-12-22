{-# LANGUAGE BangPatterns #-}
module Main (main) where

import Data.Bits
import qualified Data.ByteString as B
import qualified Data.ByteString.Unsafe as B
import Data.Int
import Data.Word
import Foreign.Marshal.Alloc (callocBytes, mallocBytes)
import Foreign.Marshal.Utils (fillBytes)
import Foreign.Ptr
import Foreign.Storable
import System.Environment (getArgs)

rnd :: Word64 -> Word64
rnd s = (s * 1103515245 + 12345) .&. 0x7fffffff
{-# INLINE rnd #-}

-- | Runs f for all numbers from a up to b.
loop :: Int -> Int -> (Int -> IO ()) -> IO ()
loop a b f = go a where go !i | i >= b = pure () | otherwise = f i >> go (i + 1)
{-# INLINE loop #-}

add :: (Storable a, Num a) => Ptr a -> Int -> a -> IO a
add p i n = do x <- peekElemOff p i; pokeElemOff p i (x + n); pure x
{-# INLINE add #-}

countWords :: IO ()
countWords = do
  text <- B.getContents
  t <- callocBytes (16 * 65536) :: IO (Ptr Word64)
  B.unsafeUseAsCStringLen text $ \(q, n) -> do
    let p = castPtr q :: Ptr Word8
        go !i !key !distinct !most
          | i > n = print (distinct :: Int) >> print (most :: Word64)
          | otherwise = do
              c <- if i < n then peekElemOff p i else pure 10
              if c > 32 then go (i + 1) (key `unsafeShiftL` 8 .|. fromIntegral c) distinct most
              else if key == 0 then go (i + 1) 0 distinct most
              else find i key distinct most (fromIntegral ((key * 0x9e3779b97f4a7c15) `unsafeShiftR` 48))
        find !i !key !distinct !most !h = do
          k <- peekElemOff t (2 * h)
          if k == key then do
            x <- add t (2 * h + 1) 1
            go (i + 1) 0 distinct (max most (x + 1))
          else if k == 0 then do
            pokeElemOff t (2 * h) key
            pokeElemOff t (2 * h + 1) 1
            go (i + 1) 0 (distinct + 1) (max most 1)
          else find i key distinct most ((h + 1) .&. 65535)
    go 0 0 0 0

sorted :: IO ()
sorted = do
  let n = 3000000
  a <- mallocBytes (4 * n) :: IO (Ptr Word32)
  b <- mallocBytes (4 * n) :: IO (Ptr Word32)
  lo <- callocBytes (8 * 2048) :: IO (Ptr Int)
  hi <- callocBytes (8 * 2048) :: IO (Ptr Int)
  let fill !i !s | i == n = pure ()
                 | otherwise = do
          let s' = rnd s
              v = fromIntegral s' `quot` 1000 :: Word32
          pokeElemOff a i v
          _ <- add lo (low v) 1
          _ <- add hi (high v) 1
          fill (i + 1) s'
      starts c !i !x | i == 2048 = pure ()
                     | otherwise = do k <- peekElemOff c i; pokeElemOff c i x; starts c (i + 1) (x + k)
      low v = fromIntegral (v .&. 2047)
      high v = fromIntegral (v `unsafeShiftR` 11 .&. 2047)
      total !i !k !t | i == n = print (t :: Int)
                     | otherwise = do v <- peekElemOff a i; total (i + 1) (if k == 6 then 0 else k + 1) (t + k * fromIntegral v)
  fill 0 42
  starts lo 0 0
  starts hi 0 0
  loop 0 n $ \i -> do v <- peekElemOff a i; j <- add lo (low v) 1; pokeElemOff b j v
  loop 0 n $ \i -> do v <- peekElemOff b i; j <- add hi (high v) 1; pokeElemOff a j v
  total 0 0 0

queens :: Word -> Word -> Word -> Int
queens 4095 _ _ = 1
queens c l r = go (complement (c .|. l .|. r) .&. 4095) 0
  where go 0 !n = n
        go f !n = let b = f .&. negate f in go (f .&. (f - 1)) (n + queens (c .|. b) ((l .|. b) `unsafeShiftL` 1) ((r .|. b) `unsafeShiftR` 1))

-- | Four numbers of 16 bits in each word, all below 2^15.
floyd :: IO ()
floyd = do
  let n = 400
      ones = 0x0001000100010001 :: Word64
      tops = 0x8000800080008000 :: Word64
  d <- mallocBytes (2 * n * n) :: IO (Ptr Int16)
  loop 0 (n * n) $ \i -> pokeElemOff d i (fromIntegral (i * 7919 `rem` 1009 + 1))
  loop 0 n $ \k -> loop 0 n $ \i -> do
    x <- peekElemOff d (i * n + k)
    let !xs = fromIntegral x * ones
        !to = castPtr (d `plusPtr` (2 * i * n)) :: Ptr Word64
        !from = castPtr (d `plusPtr` (2 * k * n)) :: Ptr Word64
    loop 0 (n `quot` 4) $ \j -> do
      a <- peekElemOff to j
      b <- peekElemOff from j
      let s = b + xs
          m = ((a .|. tops) - s) .&. tops
          less = m - m `unsafeShiftR` 15
      pokeElemOff to j (a `xor` ((a `xor` s) .&. less))
  let total !i !t | i == n * n = print (t :: Int)
                  | otherwise = do v <- peekElemOff d i; total (i + 1) (t + fromIntegral v)
  total 0 0

life :: IO ()
life = do
  a <- callocBytes (8 * 262) :: IO (Ptr Word64)
  b <- callocBytes (8 * 262) :: IO (Ptr Word64)
  let fill !i !s | i == 16384 = pure ()
                 | otherwise = do
          let s' = rnd s
          _ <- if (s' `quot` 1000) `rem` 3 == 0 then add a (3 + i `unsafeShiftR` 6) (1 `unsafeShiftL` (i .&. 63)) else pure 0
          fill (i + 1 :: Int) s'
      wrap p = loop 0 3 $ \i -> do
        peekElemOff p (256 + i) >>= pokeElemOff p i
        peekElemOff p (3 + i) >>= pokeElemOff p (259 + i)
      step p o = do
        let go !i !p0 !p1 !p2 !p3 !p4 !p5
              | i == 259 = wrap o
              | otherwise = do
                  p6 <- peekElemOff p (i + 3)
                  let down x y = x `unsafeShiftR` 1 .|. y `unsafeShiftL` 63
                      up x y = x `unsafeShiftL` 1 .|. y `unsafeShiftR` 63
                      full x y z = let q = x `xor` y in (q `xor` z, x .&. y .|. q .&. z)
                      {-# INLINE full #-}
                      (s1, c1) = full (down p3 p4) (up p3 p2) p5
                      (s2, c2) = full p1 (up p5 p4) (down p5 p6)
                      g = down p1 p2
                      h = up p1 p0
                      (one, c4) = full s1 s2 (g `xor` h)
                      c3 = g .&. h
                  pokeElemOff o i ((c1 `xor` c2 `xor` c3 `xor` c4) .&. complement (c1 .&. c2 .|. c3 .&. c4) .&. (one .|. p3))
                  go (i + 1) p1 p2 p3 p4 p5 p6
        p0 <- peekElemOff p 0; p1 <- peekElemOff p 1; p2 <- peekElemOff p 2
        p3 <- peekElemOff p 3; p4 <- peekElemOff p 4; p5 <- peekElemOff p 5
        go (3 :: Int) p0 p1 p2 p3 p4 p5
      count !i !t | i == 259 = print t
                  | otherwise = do x <- peekElemOff a i; count (i + 1) (t + popCount x)
  fill 0 42
  wrap a
  loop 0 200 $ \_ -> step a b >> step b a
  count 3 0

lcs :: IO ()
lcs = do
  let w = 47
  m <- callocBytes (8 * 4 * w) :: IO (Ptr Word64)
  v <- mallocBytes (8 * w) :: IO (Ptr Word64)
  fillBytes v 255 (8 * w)
  let kind s = fromIntegral (s `quot` 1000 .&. 3)
      fill !i !s | i == 3000 = pure s
                 | otherwise = do
          let s' = rnd s
          _ <- add m (kind s' * w + i `unsafeShiftR` 6) (1 `unsafeShiftL` (i .&. 63))
          fill (i + 1 :: Int) s'
      rows !i !s | i == (3000 :: Int) = pure ()
                 | otherwise = do
          let !s' = rnd s
              !row = m `plusPtr` (8 * w * kind s') :: Ptr Word64
              go !j !c | j == w = pure ()
                       | otherwise = do
                  x <- peekElemOff v j
                  y <- peekElemOff row j
                  let u = x .&. y
                      q = x + u + c
                  pokeElemOff v j (q .|. (x .&. complement u))
                  go (j + 1) ((u .|. (x .&. complement q)) `unsafeShiftR` 63)
          go 0 0
          rows (i + 1) s'
      count !i !t | i == w = print t
                  | otherwise = do x <- peekElemOff v i; count (i + 1) (t + 64 - popCount x)
  fill 0 42 >>= rows 0
  count 0 0

collatz :: IO ()
collatz = do
  let n = 600000
  l <- callocBytes (2 * n) :: IO (Ptr Word16)
  pokeElemOff l 1 1
  let go !i !best | i == n = print best
                  | otherwise = do
          k <- if odd i then climb i (fromIntegral i) 0 else (+ 1) <$> peekElemOff l (i `unsafeShiftR` 1)
          pokeElemOff l i k
          go (i + 1) (max best k)
      climb :: Int -> Word64 -> Word16 -> IO Word16
      climb !i !x !k = do
        let y = 3 * x + 1
            z = countTrailingZeros y
            x' = y `unsafeShiftR` z
            k' = k + fromIntegral z + 1
        if x' < fromIntegral i then (+ k') <$> peekElemOff l (fromIntegral x') else climb i x' k'
  go 2 1

-- | Odd numbers only, a part that fits in the cache at a time. i stands for 2i + 1.
sieve :: IO ()
sieve = do
  let n = 5000000
      size = 65536
      ones = 0x0101010101010101 :: Word64
  small <- callocBytes 1600 :: IO (Ptr Word8)
  ps <- mallocBytes (16 * 400) :: IO (Ptr Int)
  buf <- mallocBytes size :: IO (Ptr Word8)
  let primes !i !k | i == 1581 = pure k
                   | otherwise = do
          c <- peekElemOff small i
          if c /= 0 then primes (i + 1) k else do
            let q = 2 * i + 1
                cross !j | j >= 1600 = pure ()
                         | otherwise = pokeElemOff small j 1 >> cross (j + q)
            pokeElemOff ps (2 * k) q
            pokeElemOff ps (2 * k + 1) (2 * i * (i + 1))
            cross (2 * i * (i + 1))
            primes (i + 1) (k + 1)
  k <- primes 1 0
  let part !lo !t | lo >= n = print (t :: Int)
                  | otherwise = do
          let !m = min size (n - lo)
          fillBytes buf 0 size
          fillBytes buf 1 m
          loop 0 k $ \i -> do
            q <- peekElemOff ps (2 * i)
            at <- peekElemOff ps (2 * i + 1)
            let cross !j | j >= m = pokeElemOff ps (2 * i + 1) (j + lo)
                         | otherwise = pokeElemOff buf j 0 >> cross (j + q)
            cross (at - lo)
          if lo == 0 then pokeElemOff buf 0 0 else pure ()
          -- Eight at a time: how many there are, and the sum of their places.
          let add8 !i !count !total
                | i == size `unsafeShiftR` 3 = part (lo + size) (t + 2 * total + count * (2 * lo + 1))
                | otherwise = do
                    x <- peekElemOff (castPtr buf :: Ptr Word64) i
                    let c = fromIntegral ((x * ones) `unsafeShiftR` 56)
                        s = fromIntegral ((x * 0x0001020304050607) `unsafeShiftR` 56)
                    add8 (i + 1) (count + c) (total + 8 * i * c + s)
          add8 0 0 0
  part 0 2

main :: IO ()
main = do
  args <- getArgs
  case args of
    ["words"] -> countWords
    ["sort"] -> sorted
    ["queens"] -> print (queens 0 0 0)
    ["floyd"] -> floyd
    ["life"] -> life
    ["lcs"] -> lcs
    ["collatz"] -> collatz
    ["sieve"] -> sieve
    _ -> print (0 :: Int)
