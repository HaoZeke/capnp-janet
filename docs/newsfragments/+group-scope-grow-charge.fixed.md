Some schema requests now cost as many traversal words as in 1.6.1.
In these requests a group node comes before the node of its scope.
1.6.1 then copies the scope node again at the size of the group.
That copy keeps 12 more words charged in the tested requests.
Such a request now fails at the same traversal limit as in 1.6.1.
