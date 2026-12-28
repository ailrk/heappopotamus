module Main where
-- threads that begin and end all the time and make much: with a big nursery (+RTS -A32m) a collection comes some 80 times a
-- second, and there is a hundred times as much of what is new as of what stays
import Control.Concurrent
import Control.Exception (evaluate)
import Control.Monad
import System.IO.Unsafe (unsafePerformIO)

data Person = Person { name :: String, age :: !Int }

people :: MVar [Person]
people = unsafePerformIO (newMVar [])
{-# NOINLINE people #-}

main :: IO ()
main = do
  let kept = [ Person ("person-" ++ show i) i | i <- [1 .. 3000] ]
  _ <- evaluate (sum [ length (name p) + age p | p <- kept ])
  _ <- swapMVar people kept
  replicateM_ 4 $ forkIO $ forever $ do
    waits <- forM [1 .. 100 :: Int] $ \i -> do
      done <- newEmptyMVar
      _ <- forkIO (evaluate (sum [ age (Person (show k) k) | k <- [i .. i + 300] ]) >>= putMVar done)
      pure done
    mapM_ takeMVar waits
  threadDelay 600000000
  readMVar people >>= print . length
