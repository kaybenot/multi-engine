# The account service in a container. Put a reverse proxy with TLS in front of it (Caddy, nginx, a cloud
# load balancer) and set Accounts__BehindProxy=true.
#   docker build -t accounts .
#   docker run -p 8080:8080 -e ACCOUNTS_SIGNING_KEY="$(cat signing.pem)" -e Accounts__PublicUrl=https://accounts.example.com \
#     -e Accounts__Database__Provider=postgres -e Accounts__Database__Connection="Host=db;Database=accounts;Username=accounts;Password=..." accounts
FROM mcr.microsoft.com/dotnet/sdk:11.0 AS build
WORKDIR /src
COPY . .
RUN dotnet publish AccountService.csproj -c Release -o /out

FROM mcr.microsoft.com/dotnet/aspnet:11.0
WORKDIR /app
COPY --from=build /out .
ENV ASPNETCORE_URLS=http://+:8080 Accounts__BehindProxy=true
USER app
EXPOSE 8080
ENTRYPOINT ["dotnet", "AccountService.dll"]
