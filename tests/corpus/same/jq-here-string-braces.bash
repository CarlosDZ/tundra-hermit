jq -c '.sum = add(.xs[])' <<< '{"xs":[1,2,3]}'
