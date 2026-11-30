FROM --platform=linux/amd64 erlang:29-slim

ENV LANG=C.UTF-8
WORKDIR /app
COPY release/ ./

EXPOSE 8080
CMD ["bin/latency_fly", "start"]
