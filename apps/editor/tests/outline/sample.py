import os

class Store:
    def __init__(self):
        self.items = []

    @property
    def size(self):
        return len(self.items)

async def fetch(url):
    def inner():
        pass
    return url
