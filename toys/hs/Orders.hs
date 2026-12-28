module Main where
-- 3,000 orders, each with a number of its own; every fifth of a second five go and five come, one is written; much garbage
import Control.Concurrent
import Control.Exception (evaluate)
import Control.Monad
import Data.IORef
import qualified Data.Map.Strict as M
data Order = Order { number :: !Int, buyer :: !String, cents :: !Int, state :: !Int }
main :: IO ()
main = do
  let new i = let b = "buyer " ++ show (i `mod` 97) in length b `seq` Order i b ((i * 7919) `mod` 5000) 0
  all' <- newIORef $! M.fromList [ (i, new i) | i <- [100000 .. 102999] ]
  _ <- forkIO $ forever $ evaluate (sum [ length (show k) | k <- [1 .. 30000 :: Int] ]) >> threadDelay 5000
  forM_ [103000, 103005 ..] $ \i -> do
    threadDelay 200000
    modifyIORef' all' $ \m -> let m1 = foldr (\k -> M.insert k (new k)) (M.drop 5 m) [i .. i + 4]
                              in M.adjust (\o -> o { state = i }) (i - 1500) m1
