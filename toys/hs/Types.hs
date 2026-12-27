-- A Haskell heap whose numbers are known: so many of each type, all in use, after a collection of everything
-- (tests/types.py has the same numbers). Thunks that nobody forces, a function kept with its argument, a Map, a list,
-- an array; and with "leak" a sum that is put off, more of it at each turn.
--
--   toy-hs-types [leak]
module Main (main) where

import Control.Concurrent (threadDelay)
import Control.Monad (forM_, when)
import Data.IORef
import qualified Data.Map.Strict as Map
import System.Environment (getArgs)
import System.Mem (performMajorGC)

data Tree = Leaf | Node Tree !Int Tree

data Account = Account { owner :: String, number :: !Int, balance :: !Double }

data Lazy = Lazy Int

grown :: Int -> Int -> Tree
grown lo hi
  | lo > hi = Leaf
  | otherwise = let m = (lo + hi) `div` 2 in Node (grown lo (m - 1)) m (grown (m + 1) hi)
{-# NOINLINE grown #-}

force :: Tree -> Int
force Leaf = 0
force (Node l _ r) = force l + 1 + force r

slow :: Int -> Int
slow n = if n < 0 then 0 else slow (n - 1)
{-# NOINLINE slow #-}

putOff :: Int -> Lazy
putOff n = Lazy (slow n)
{-# NOINLINE putOff #-}

adder :: Int -> Int -> Int
adder a = \b -> slow a + b
{-# NOINLINE adder #-}

main :: IO ()
main = do
  args <- getArgs
  let tree = grown 1 40000
      accounts = Map.fromList [(i, Account "somebody" i (fromIntegral i / 4)) | i <- [1 .. 3000 :: Int]]
  trees <- newIORef tree
  people <- newIORef accounts
  waiting <- newIORef (map putOff [1 .. 5000])
  adders <- newIORef (map adder [1 .. 700])
  total <- newIORef (0 :: Int)
  _ <- return $! force tree
  _ <- return $! Map.size accounts
  readIORef waiting >>= \w -> return $! length (map (\(Lazy _) -> ()) w)
  readIORef waiting >>= mapM_ (\l -> l `seq` return ())
  readIORef adders >>= mapM_ (\f -> f `seq` return ())
  performMajorGC
  putStrLn "ready"
  go <- newIORef True -- (always: but the compiler can't know, and so what is read after the loop is kept)
  let loop = do
        threadDelay 100000
        when ("leak" `elem` args) $ do
          forM_ [1 .. 2000] $ \i -> modifyIORef total (+ i)
          performMajorGC
        again <- readIORef go
        when again loop
  loop
  -- (kept to the end)
  readIORef trees >>= print . force
  readIORef people >>= print . Map.size
  readIORef waiting >>= print . length
  print . length =<< readIORef adders
  print =<< readIORef total
