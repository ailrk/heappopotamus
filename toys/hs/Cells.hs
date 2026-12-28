module Main (main) where
-- Old objects whose fields are worked out all the time, while others that look the same are made and dropped. Every number in a
-- Cell is the Cell's own; the others have numbers from a million on. Whoever reads a place after a collection has given it to
-- another object finds one of those (tests/cells.py)
import Control.Concurrent
import Control.Exception (evaluate)
import Control.Monad
import Data.IORef
import System.IO.Unsafe (unsafePerformIO)
import System.Mem (performMajorGC)

data Inner = Inner { of_ :: !Int, half :: !Double }
data Cell = Cell { cell :: !Int, one :: (Int, String), two :: Inner, three :: Maybe Inner, four :: String, low :: Maybe Int }
data Fake = Fake { me :: !Int, name :: String, inner :: !Inner, pair :: (Int, String), more :: Maybe Inner }

kept :: IORef [Cell]
kept = unsafePerformIO (newIORef [])
{-# NOINLINE kept #-}

text :: Int -> IO String
text i = evaluate (let s = 'n' : show i in length s `seq` s)
{-# NOINLINE text #-}

fake :: Int -> IO Fake
fake i = do
  n <- text i
  x <- evaluate (i + 0)
  m <- evaluate (Inner i 0.5)
  evaluate (Fake i n (Inner i 0.25) (x, n) (Just m))
{-# NOINLINE fake #-}

mkOne :: Int -> (Int, String)
mkOne k = let t = 'n' : show k in (k, t)
{-# NOINLINE mkOne #-}
mkTwo :: Int -> Inner
mkTwo k = Inner k 0.5
{-# NOINLINE mkTwo #-}
mkThree :: Int -> Maybe Inner
mkThree k = let i = Inner k 1.5 in i `seq` Just i
{-# NOINLINE mkThree #-}
mkFour :: Int -> String
mkFour k = 'n' : show k
{-# NOINLINE mkFour #-}
-- (GHC has the small numbers once, as constants of the program: in its zeroed data since 9.12)
mkLow :: Int -> Maybe Int
mkLow k = let i = k `mod` 10 in i `seq` Just i
{-# NOINLINE mkLow #-}

main :: IO ()
main = do
  fakes <- newIORef []
  forM_ [1, 2] $ \w -> forkIO $ forM_ (cycle [1000000 * w .. 1000000 * w + 900000]) $ \i -> do
    f <- fake i
    when (i `mod` 5000 == 0) $ atomicModifyIORef' fakes (\l -> (take 50 (f : l), ()))
    when (i `mod` 1000 == 0) $ threadDelay 1500
  forever $ do
    cells <- forM [1 .. 3000] $ \k -> evaluate (Cell k (mkOne k) (mkTwo k) (mkThree k) (mkFour k) (mkLow k))
    writeIORef kept cells
    performMajorGC >> performMajorGC
    forM_ cells $ \c -> do
      _ <- evaluate (let (a, t) = one c in a + length t)
      _ <- evaluate (of_ (two c))
      _ <- evaluate (maybe 0 of_ (three c))
      _ <- evaluate (length (four c))
      _ <- evaluate (maybe 0 id (low c))
      threadDelay 1000
