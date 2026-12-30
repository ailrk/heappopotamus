-- As tests/chosen.c, in Haskell (tests/chosen.py --still): nothing in it changes where it leads to, but it collects all the time, and all is moved
module Main (main) where

import Control.Concurrent (threadDelay)
import Control.Monad (forM, forM_, forever)
import Control.Exception (evaluate)
import Foreign.StablePtr (newStablePtr)
import System.Environment (getArgs)
import System.Mem (performMajorGC)

data Leaf = Leaf {leafId :: !Int, twice :: !Int}

data Hub = Hub {hubId :: !Int, first :: !Leaf, again :: !Leaf, second :: !Leaf, turning :: !Leaf} | NoHub

data Owner = Owner {ownerId :: !Int, hub :: !Hub}

main :: IO ()
main = do
  n <- length <$> getArgs -- (0; said so that nothing is worked out while it is compiled)
  leaves <- forM [n .. n + 8] $ \i -> evaluate (Leaf i (2 * i))
  one <- evaluate (Hub (77 + n) (leaves !! 1) (leaves !! 1) (leaves !! 2) (leaves !! 3))
  owners <- forM [(100, one), (101, one), (102, NoHub)] $ \(i, h) -> evaluate (Owner (i + n) h)
  forM_ leaves newStablePtr
  forM_ owners newStablePtr
  forever $ do
    performMajorGC
    threadDelay 700000
